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
// Groups and guilds WS17b, the held stop (QuestGroupRules::Hold) and the inputs key (QuestGroupKey.h), the plan's
// invariants 5, 2 and 3:
// 7. walking or a counter that stays open asks no new plan; every change the plan reads asks one;
// 8. every stop ends within its bound, a wait within WaitSeconds;
// 9. a stop that is over is not the next stop held (a late plan that leads there takes nothing).
// Groups and guilds WS17e, the party stop (PartyReady, PartyWaitOver), over generated party stops whose members arrive
// at random seconds or never, before a danger entry, an elite target or both:
// 10. a party stop begins no fight while the members at the spot do not hold together (PartyReady false), an away
//     member's strength counting nothing;
// 11. a member that never arrives holds the stop up no longer than WaitSeconds: then it is away, and the fight begins
//     or the stop drops out.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "QuestGroupEvents.h"
#include "QuestGroupKey.h"
#include "QuestGroupRules.h"

using namespace Planner::QuestGroupRules;
namespace EliteQuest = Planner::EliteQuest;
using Planner::ObjectiveKind;
using Planner::QuestIndex;
using Planner::QuestObjective;
using Planner::QuestOrder;
using Planner::QuestOrderWord;
using Planner::QuestRecord;
using Planner::QuestSlot;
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
    return Member{{shared, 1.0f}, {alone, 1.0f}, level, friendScore, sociability, {}};
}

// The values the tables below are written for, whatever the defaults are tuned to
Tuning Pinned()
{
    Tuning tuning;
    tuning.StayMarginPercent = 10;
    tuning.MaxStayMarginPercent = 25;
    tuning.JoinStepPercent = 5;
    tuning.PairBonusPercent = 10;
    tuning.FourthStepPercent = 10;
    return tuning;
}

Member Idle(float alone)
{
    Member member = At(0.0f, alone);
    member.shared = {0.0f, 0.0f, true};
    return member;
}

void Table()
{
    Tuning const tuning = Pinned();
    // In a group of three (no pair bonus)
    Check(Stays(At(9.0f, 10.0f), tuning, 3), "ten percent below alone stays");
    Check(!Stays(At(8.9f, 10.0f), tuning, 3), "more than ten percent below alone leaves");
    Check(Margin(At(1.0f, 1.0f), tuning, 3) == 0.1f, "a stranger's margin is the base");
    Check(!Stays(At(8.0f, 10.0f), tuning, 3), "a stranger does not give up a fifth");
    Check(Stays(At(7.6f, 10.0f, 20, tuning.CloseFriendScore, 1.0f), tuning, 3),
          "the most sociable close friend gives up a quarter");
    Check(!Stays(At(7.4f, 10.0f, 20, tuning.CloseFriendScore * 10, 1.0f), tuning, 3), "and no more");
    Check(Margin(At(1.0f, 1.0f, 20, 0, -1.0f), tuning, 3) == 0.1f, "an unsociable bot keeps the base");
    Check(Stays(At(8.5f, 10.0f, 20, tuning.CloseFriendScore), tuning, 3), "a close friend alone widens halfway");
    // WS18c (WS.57): a pair's stay test lies the pair bonus lower; a member with no stop of its own stays (WS.56)
    Check(std::fabs(Margin(At(1.0f, 1.0f), tuning, 2) - 0.2f) < 1e-6f && Stays(At(8.1f, 10.0f), tuning, 2) &&
              !Stays(At(7.9f, 10.0f), tuning, 2),
          "a pair's member gives up the margin and the pair bonus");
    Check(Stays(Idle(10.0f), tuning, 2) && Stays(Idle(10.0f), tuning, 4) && Shortfall(Idle(10.0f), tuning, 3) == 0.0f,
          "a member with no stop of its own stays and falls short by nothing");
    Check(!Stays(At(0.0f, 10.0f), tuning, 2) && Shortfall(At(0.0f, 10.0f), tuning, 2) == 1.0f,
          "a member with figures that earns nothing on the plan does not stay: no figure is not rate 0");
    Check(Review(Idle(10.0f), Use::Quest, 0, Moment::RouteEnd, tuning, 2) == Verdict::Stay &&
              Review(Idle(10.0f), Use::Activity, 0, Moment::RouteEnd, tuning, 2) == Verdict::Activity,
          "a member with no stop of its own leaves only by an activity or its time away");

    // WS13c-2: at one plan only the member that falls shortest leaves; the rest are reviewed on the plan without it
    Check(Shortfall(At(9.0f, 10.0f), tuning, 3) == 0.0f && Shortfall(At(0.0f, 0.0f), tuning, 3) == 0.0f,
          "a member that stays, or has nothing alone either, falls short by nothing");
    Check(Shortfall(At(4.5f, 10.0f), tuning, 3) > 0.49f && Shortfall(At(4.5f, 10.0f), tuning, 3) < 0.51f,
          "the shortfall is a share of the rate it needs");
    std::vector<Member> const reviewed{At(8.0f, 10.0f), At(2.0f, 10.0f), At(10.0f, 10.0f), At(1.0f, 10.0f)};
    Check(Leaver(reviewed, 0b0111u, tuning) == 1, "the one that falls shortest of those reviewed leaves");
    Check(Leaver(reviewed, 0b1111u, tuning) == 3, "a member reviewed too and shorter still leaves first");
    Check(Leaver(reviewed, 0b0100u, tuning) == -1 && Leaver(reviewed, 0u, tuning) == -1,
          "nobody leaves when those reviewed stay");
    // Groups-3 GC21: the job weighs the members to price too, but only the review's mask judges
    Check(
        Leaver(reviewed, 0b0101u, tuning) == 0 && Shortfall(reviewed[3], tuning, 4) > Shortfall(reviewed[0], tuning, 4),
        "a member only priced never leaves, however short it falls");
    // Groups-2 GR16d (plan 3.4(c)): a company member with nothing of its own near its person and work of its own
    // elsewhere does not stay and is the leaver; one with no work of its own anywhere stays; the person, never
    // reviewed, is never the leaver
    Member elsewhere = Idle(10.0f);
    elsewhere.shared = AtPerson(elsewhere.shared);
    Member nowhere = Idle(0.0f);
    nowhere.shared = AtPerson(nowhere.shared);
    std::vector<Member> const company{Idle(0.0f), elsewhere, nowhere};
    Check(!Stays(elsewhere, tuning, 3) && Shortfall(elsewhere, tuning, 3) == 1.0f && Stays(nowhere, tuning, 3),
          "a company member with nothing near its person and its own work elsewhere does not stay");
    Check(Leaver(company, 0b110u, tuning) == 1 && Leaver(company, 0b100u, tuning) == -1,
          "of a company's reviewed members the one with its work elsewhere leaves; the person is never reviewed");

    // WS18c (WS.57): a pair's bar lies the pair bonus (10) below alone; a third raises it by the join step (5), a
    // fourth by the fourth step (10) more
    std::vector<Member> group{At(10.0f, 10.0f)};
    Check(Join(At(8.9f, 10.0f), false, group, tuning) == Answer::Gain, "a pair below its bar is refused");
    Check(Join(At(9.1f, 10.0f), false, group, tuning) == Answer::Join, "a pair joins a little below alone");
    Check(Join(At(9.1f, 10.0f), true, group, tuning) == Answer::Grouped, "groups do not merge");
    Check(Join(At(9.1f, 10.0f, 25), false, group, tuning) == Answer::Gap, "five levels apart is too far");
    Check(Join(At(9.1f, 10.0f, 16), false, group, tuning) == Answer::Join, "four levels below joins");
    Check(Join(At(0.0f, 0.0f), false, group, tuning) == Answer::Gain, "two empty routes form no group");
    Check(Join(Idle(0.0f), false, group, tuning) == Answer::Gain &&
              Join(Idle(10.0f), false, group, tuning) == Answer::Gain,
          "a newcomer with no stop of its own does not join");
    Check(Join(At(9.1f, 10.0f), false, std::vector<Member>{Idle(10.0f)}, tuning) == Answer::Join,
          "a member with no stop of its own does not refuse");
    group.push_back(At(10.0f, 10.0f));
    Check(Join(At(9.4f, 10.0f), false, group, tuning) == Answer::Gain, "a third member needs the join step more");
    Check(Join(At(9.6f, 10.0f), false, group, tuning) == Answer::Join, "and joins with it");
    group.push_back(At(5.0f, 10.0f));
    Check(Join(At(12.0f, 10.0f), false, group, tuning) == Answer::Member, "no member falls below its margin");
    group.back() = At(10.0f, 10.0f);
    Check(Join(At(10.4f, 10.0f), false, group, tuning) == Answer::Gain, "a fourth needs the fourth step more");
    Check(Join(At(10.6f, 10.0f), false, group, tuning) == Answer::Join, "the fourth joins");
    group.push_back(At(10.0f, 10.0f));
    Check(Join(At(99.0f, 10.0f), false, group, tuning) == Answer::Full, "there is no fifth");
    std::printf("bars (pair bonus 10, join step 5, fourth step 10): pair %.2f, third %.2f, fourth %.2f of alone\n",
                JoinBar(At(1.0f, 1.0f), std::vector<Member>(1), tuning),
                JoinBar(At(1.0f, 1.0f), std::vector<Member>(2), tuning),
                JoinBar(At(1.0f, 1.0f), std::vector<Member>(3), tuning));

    Member const poor = At(1.0f, 10.0f);
    Check(Review(poor, Use::Quest, 0, Moment::Between, tuning, 3) == Verdict::Stay, "no comparison between breaks");
    for (Moment const moment : {Moment::Join, Moment::Checkpoint, Moment::RouteEnd})
        Check(Review(poor, Use::Quest, 0, moment, tuning, 3) == Verdict::Rate, "a break compares the rates");

    Check(Classify(GoalKind::Quest, false, false) == Use::Quest, "the quest goal stays");
    Check(Classify(GoalKind::Quest, true, false) == Use::Activity, "the class quest leaves");
    Check(Classify(GoalKind::None, false, false) == Use::Quest, "no goal chosen stays");
    Check(Classify(GoalKind::EliteQuest, false, false) == Use::Quest, "the group's elite request stays (WS3b)");
    Check(Classify(GoalKind::Dungeon, false, false) == Use::Quest, "the group's dungeon request stays (WD26)");
    Check(Classify(GoalKind::Join, false, false, true) == Use::Quest,
          "the way to its own group's meeting place stays (WS3b: a member while its group gathers)");
    Check(Classify(GoalKind::Join, false, false, false) == Use::Activity,
          "a taken Join to another purpose's asker is an activity (WS20a, WS.77: the member leaves the group's route)");
    Check(Classify(GoalKind::Money, false, true) == Use::Interlude, "the run back after a death is an interlude");
    for (GoalKind const kind : {GoalKind::Errand, GoalKind::BuyBag, GoalKind::SickWait, GoalKind::Hearth})
        Check(Classify(kind, false, false) == Use::Interlude, "an interlude kind");
    for (GoalKind const kind :
         {GoalKind::Grind, GoalKind::MoveZone, GoalKind::Money, GoalKind::Gather, GoalKind::TravelElsewhere,
          GoalKind::Fish, GoalKind::Join, GoalKind::Objective, GoalKind::GuildMeet})
        Check(Classify(kind, false, false) == Use::Activity, "an activity kind");

    // WS17c: the group moves on from its stop by StopOver (WS13b's MovesOn folded in)
    Stop const unbound{QuestOrderWord::Field, 1, 0, 0xffffffffu};
    Check(StopOver(unbound, {true, false, false, 0}, 0, tuning) == StopEnd::None, "a stop with work is kept");
    Check(StopOver(unbound, {true, true, false, tuning.WaitSeconds}, 0, tuning) == StopEnd::None,
          "work outlasts the wait");
    Check(StopOver(unbound, {false, false, false, 0}, 0, tuning) == StopEnd::Done,
          "a stop without work is left at once");

    // WS18d (WS.63): an ask in flight blocks its pair and stamps nothing; a refusal stamps it for AskSeconds; a yes
    // or a job not posted releases it at once; a new `left` judgement clears a bot's (or group's) stamps
    PairMemory memory;
    Check(memory.MayAsk(1, 2, 100, tuning), "a new pair is asked");
    Check(memory.TakeAsk(1, 2, 100, tuning, false), "the ask is taken");
    Check(!memory.MayAsk(2, 1, 100, tuning) && !memory.TakeAsk(2, 1, 101, tuning, false),
          "an ask in flight blocks the pair either way round");
    Check(memory.Stamped() == 0 && memory.InFlight() == 1, "a fresh ask stamps nothing");
    Check(memory.MayAsk(1, 3, 101, tuning), "another pair is asked");
    memory.Refused(2, 1, 110);
    Check(memory.InFlight() == 0 && memory.Stamped() == 1, "the refusal ends the flight and stamps");
    Check(!memory.MayAsk(1, 2, 110 + tuning.AskSeconds - 1, tuning), "a refusal blocks for AskSeconds");
    Check(!memory.MayAsk(2, 1, 110 + tuning.AskSeconds - 1, tuning), "either way round");
    memory.Prune(110 + tuning.AskSeconds - 1, tuning);
    Check(memory.Stamped() == 1, "a stamp in its time is kept");
    Check(memory.MayAsk(2, 1, 110 + tuning.AskSeconds, tuning), "asked again after AskSeconds");
    memory.Prune(110 + tuning.AskSeconds, tuning);
    Check(memory.Stamped() == 0, "and forgotten");

    Check(memory.TakeAsk(1, 2, 300, tuning, false), "asked again");
    memory.Release(1, 2);
    Check(memory.Stamped() == 0 && memory.InFlight() == 0 && memory.MayAsk(2, 1, 300, tuning),
          "a release (a join, a dropped yes) allows the pair at once");

    // The clear: a bot's refusals go, the others' stay; a group's guid clears the group's pairs
    constexpr std::uint64_t GROUP = 0x1F10000000000007ull;
    for (std::uint64_t const other : {std::uint64_t{2}, std::uint64_t{3}, GROUP})
    {
        Check(memory.TakeAsk(1, other, 400, tuning, false), "asked before the clear");
        memory.Refused(1, other, 401);
    }
    Check(memory.TakeAsk(8, 9, 400, tuning, false), "another pair asked");
    memory.Refused(9, 8, 401);
    Check(memory.TakeAsk(6, GROUP, 400, tuning, false), "a newcomer asks the group");
    memory.Refused(6, GROUP, 401);
    Check(memory.TakeAsk(1, 5, 402, tuning, false), "an ask in flight of the bot");
    memory.Clear(1);
    Check(memory.MayAsk(1, 2, 402, tuning) && memory.MayAsk(3, 1, 402, tuning) && memory.MayAsk(GROUP, 1, 402, tuning),
          "Clear(a) frees a's pairs");
    Check(!memory.MayAsk(8, 9, 402, tuning) && !memory.MayAsk(6, GROUP, 402, tuning), "and leaves the others'");
    Check(!memory.MayAsk(1, 5, 402, tuning), "a clear leaves the asks in flight to their answers");
    memory.Clear(GROUP);
    Check(memory.MayAsk(6, GROUP, 402, tuning) && !memory.MayAsk(8, 9, 402, tuning), "Clear(group) frees the group's");

    // Prune bounds both: a stamp by AskSeconds, an ask whose answer never came by FLIGHT_SECONDS
    memory.Prune(402 + PairMemory::FLIGHT_SECONDS - 1, tuning);
    Check(memory.InFlight() == 1, "an ask in flight is kept within its bound");
    memory.Prune(402 + PairMemory::FLIGHT_SECONDS, tuning);
    Check(memory.InFlight() == 0 && memory.MayAsk(5, 1, 402 + PairMemory::FLIGHT_SECONDS, tuning),
          "an ask whose answer never came ends");
    memory.Prune(401 + tuning.AskSeconds, tuning);
    Check(memory.Stamped() == 0 && memory.InFlight() == 0, "every stamp ends");

    // WS16d-2 (WS.41): a side in an interlude is not asked, and that refusal writes nothing
    Check(!memory.TakeAsk(4, 5, 200, tuning, true), "a side in an interlude is not asked");
    Check(memory.Stamped() == 0 && memory.InFlight() == 0 && memory.MayAsk(5, 4, 200, tuning),
          "the refusal writes nothing");
    Check(memory.TakeAsk(5, 4, 201, tuning, false), "asked at its next moment after the interlude");
    Check(!memory.TakeAsk(4, 5, 202, tuning, false), "then held while in flight as every ask");
}

struct Generator
{
    std::mt19937 random{SEED};
    std::mt19937 seatRandom{SEED + 31};  // its own stream: the seats leave the other draws as they were

    // A class, a talent tab (plus one; now and then unknown) and a healing spec (priest 5, paladin 2, shaman 7, druid
    // 11)
    Seat AnySeat()
    {
        constexpr std::uint8_t CLASSES[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 11};
        auto const draw = [this](std::uint32_t low, std::uint32_t high)
        { return std::uniform_int_distribution<std::uint32_t>(low, high)(seatRandom); };
        Seat seat;
        seat.classId = CLASSES[draw(0, 9)];
        seat.spec = static_cast<std::uint8_t>(draw(0, 9) ? draw(1, 3) : 0);
        seat.heals =
            (seat.classId == 2 || seat.classId == 5 || seat.classId == 7 || seat.classId == 11) && draw(0, 2) == 0;
        return seat;
    }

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
        Member member{shared,
                      alone,
                      static_cast<std::uint8_t>(Number(18, 28)),
                      Number(0, tuning.CloseFriendScore * 2),
                      static_cast<float>(Number(0, 200)) / 100.0f - 1.0f,
                      AnySeat()};
        return member;
    }

    // Within the config family's bounds
    Tuning Any()
    {
        Tuning tuning;
        tuning.StayMarginPercent = Number(0, 50);
        tuning.MaxStayMarginPercent = Number(0, 50);
        tuning.JoinStepPercent = Number(1, 50);
        tuning.PairBonusPercent = Number(1, 50);
        tuning.FourthStepPercent = Number(1, 50);
        tuning.LevelGap = Number(0, 10);
        tuning.CloseFriendScore = Number(1, 2000);
        tuning.WaitSeconds = Number(1, 3600);
        tuning.AwaySeconds = Number(1, 86400);
        tuning.FitHealer = Number(0, 50);
        tuning.FitNewClass = Number(0, 50);
        tuning.FitSameSpec = Number(0, 50);
        return tuning;
    }
};

void Search()
{
    Generator generate;
    std::size_t joins = 0;
    std::size_t full = 0;
    std::size_t broken[9]{};
    std::size_t fitted = 0;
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
            // WS17d: the newcomer passes its own stay test on the joining figures, whatever the fit; the answer does
            // not depend on the order the members are listed in
            std::vector<Member> const reversed(with.rbegin(), with.rend());
            broken[7] +=
                !Stays(newcomer, tuning, with.size() + 1) || Join(newcomer, false, reversed, tuning) != Answer::Join;
            fitted += FitOf(newcomer, with, tuning) != 0;
            group = with;
            group.push_back(newcomer);
            full += group.size() == MAX_MEMBERS;
            broken[1] += group.size() > MAX_MEMBERS;
            for (Member const& member : group)
            {
                broken[2] += !Stays(member, tuning, group.size());
                broken[3] += Review(member, Use::Quest, 0, Moment::Join, tuning, group.size()) != Verdict::Stay;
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
        broken[4] += Stays(one, strict, 3) != (one.shared.Rate() >= one.alone.Rate());

        // WS18c (WS.57): a pair's bar lies below alone whatever the fit; each seat beyond the pair raises it, the
        // fourth more than the third, unless both stand at the stay test's floor (WS.51)
        Member asker = generate.Bot(tuning);
        std::vector<Member> const seats{asker, generate.Bot(tuning), generate.Bot(tuning)};
        Member const fitless = At(1.0f, 1.0f);
        float const pair = JoinBar(one, std::span<Member const>(seats.data(), 1), tuning);
        float const third = JoinBar(fitless, std::span<Member const>(seats.data(), 2), tuning);
        float const fourth = JoinBar(fitless, std::span<Member const>(seats.data(), 3), tuning);
        float const floor = 1.0f - static_cast<float>(tuning.StayMarginPercent) / 100.0f;
        broken[8] += !(pair < 1.0f) || !(JoinBar(fitless, std::span<Member const>(seats.data(), 1), tuning) < third);
        broken[8] += fourth < third || (fourth == third && third > floor);
        broken[8] +=
            !(Step(4, tuning) > Step(3, tuning) && Step(3, tuning) > Step(2, tuning) && Step(2, tuning) < 0.0f);

        std::uint32_t const waited = generate.Number(0, 200000);
        StopEnd const waitEnd =
            StopOver({QuestOrderWord::Field, 1, 0, 0xffffffffu}, {false, true, false, waited}, 0, tuning);
        broken[5] += waited >= tuning.WaitSeconds && waitEnd != StopEnd::Waited;
        broken[5] += waited < tuning.WaitSeconds && waitEnd != StopEnd::None;
        Moment const moment = static_cast<Moment>(generate.Number(0, 3));
        Verdict const interlude = Review(one, Use::Interlude, waited, moment, tuning, 2);
        broken[5] += waited >= tuning.AwaySeconds && interlude != Verdict::Away;
        broken[6] += waited < tuning.AwaySeconds && interlude != Verdict::Stay;
        broken[6] += Review(one, Use::Activity, waited, moment, tuning, 2) != Verdict::Activity;
    }

    Check(joins > SEARCHES / 2 && full > SEARCHES / 100, "the search forms groups, full ones too");
    Check(!broken[1], "never more than four, nor further apart than the gap");
    Check(!broken[2], "a join takes no member below its stay test");
    Check(!broken[3], "no group forms and ends on the same inputs");
    Check(!broken[4], "with margin 0 the rule is alone or not");
    Check(!broken[5], "every wait ends by its bound");
    Check(!broken[6], "an interlude never leaves, an activity always does");
    Check(!broken[7], "a joiner passes its own stay test on the joining figures, in any member order (WS17d)");
    Check(!broken[8], "a pair's bar lies below alone, a fourth member needs more than a third (WS18c)");
    Check(fitted > joins / 4, "the search joins on a fit too");
    std::printf("search: seed %u, %d runs, %zu joins, %zu full groups\n", SEED, SEARCHES, joins, full);
}

// Groups and guilds WS17b: the held stop and the inputs key
constexpr int HOLD_EVENTS = 60;
constexpr std::uint32_t NODES = 5;

QuestOrder Order(std::uint32_t node, float walk, float stay)
{
    QuestOrder order;
    order.node = node;
    order.walkMinutes = walk;
    order.minutes = stay;
    return order;
}

void HeldStop()
{
    Tuning const tuning;  // WaitSeconds 120
    Stop const stop{QuestOrderWord::Field, 7, 1000, 1000 + 600000};
    Check(StopOver(stop, {true, false, false, 0}, 1000, tuning) == StopEnd::None, "a stop with present work is held");
    Check(StopOver(stop, {false, false, false, 0}, 1000, tuning) == StopEnd::Done,
          "no own work there, present or away: done");
    Check(StopOver(stop, {true, false, true, 0}, 1000, tuning) == StopEnd::Failed,
          "a failed order there ends it with work left");
    Check(StopOver(stop, {false, true, false, 119}, 1000, tuning) == StopEnd::None, "an away member's work is waited");
    Check(StopOver(stop, {false, true, false, 120}, 1000, tuning) == StopEnd::Waited, "for WaitSeconds");
    Check(StopOver(stop, {true, true, false, 500}, 1000, tuning) == StopEnd::None, "present work makes no wait");
    Check(StopOver(stop, {true, false, false, 0}, 600999, tuning) == StopEnd::None, "a stop within its bound is held");
    Check(StopOver(stop, {true, false, false, 0}, 601000, tuning) == StopEnd::Bound, "its bound ends it");
    Check(StopOver(Stop{}, {false, false, true, 999}, 0, tuning) == StopEnd::None, "nothing held is never over");
    Stop const wrapped{QuestOrderWord::Field, 7, 0xffffff00u, 0xffffff00u + 600000u};
    Check(StopOver(wrapped, {true, false, false, 0}, 0xffffff00u + 1000u, tuning) == StopEnd::None &&
              StopOver(wrapped, {true, false, false, 0}, 0xffffff00u + 600000u, tuning) == StopEnd::Bound,
          "the clock's wrap ends nothing early, nor late");
    Check(static_cast<int>(StopEnd::Done) == 1 && static_cast<int>(StopEnd::Failed) == 2 &&
              static_cast<int>(StopEnd::Waited) == 3 && static_cast<int>(StopEnd::Bound) == 4,
          "the row's codes are 1 to 4");
    Check(std::string(Word(StopEnd::Done)) == "done" && std::string(Word(StopEnd::Failed)) == "failed" &&
              std::string(Word(StopEnd::Waited)) == "waited" && std::string(Word(StopEnd::Bound)) == "bound",
          "the reasons' words");
    Check(BoundMs(3.0f, 5.0f, tuning) == 960000, "the bound is twice the planned walk and stay");
    Check(BoundMs(0.0f, 0.0f, tuning) == 120000 && BoundMs(-1.0f, std::nanf(""), tuning) == 120000,
          "an order planned at no minutes is held WaitSeconds");
    Check(BoundMs(1e9f, 0.0f, tuning) == 86400000, "and none longer than a day");

    Hold hold;
    QuestOrder const a = Order(11, 2.0f, 3.0f);
    QuestOrder const b = Order(12, 1.0f, 1.0f);
    QuestOrder const c = Order(13, 0.0f, 0.0f);
    Hold::Change change = hold.Plan(&a, true, false, 1000, tuning);
    Check(change.taken && hold.Held().node == 11 && hold.Held().boundMs == 601000,
          "the first plan's first stop is held, bound by its order");
    change = hold.Plan(&a, false, true, 3000, tuning);
    Check(!change.taken && change.ended == StopEnd::None && hold.WaitFromMs() == 3000,
          "only away members with work there: the wait begins");
    change = hold.Tick(122999, tuning);
    Check(change.ended == StopEnd::None, "the wait runs WaitSeconds");
    change = hold.Tick(123000, tuning);
    Check(change.ended == StopEnd::Waited && change.endedNode == 11 && !hold.Held().Held() && hold.Left() == 11,
          "then the stop is over and left");
    change = hold.Plan(&a, true, false, 130000, tuning);
    Check(!change.taken && !hold.Held().Held(), "a plan asked before the stop was over takes nothing");
    change = hold.Plan(&b, true, false, 131000, tuning);
    Check(change.taken && hold.Held().node == 12 && hold.Held().boundMs == 131000 + 240000, "the next stop is held");
    change = hold.Plan(&b, false, true, 132000, tuning);
    change = hold.Plan(&b, true, true, 133000, tuning);
    Check(change.ended == StopEnd::None && !hold.WaitFromMs(), "present work again ends the wait, not the stop");
    change = hold.Failed(11, 134000, tuning);
    Check(change.ended == StopEnd::None && hold.Held().node == 12, "an order failed elsewhere ends nothing");
    change = hold.Failed(12, 135000, tuning);
    Check(change.ended == StopEnd::Failed && hold.Left() == 12, "an order failed at the stop ends it");
    change = hold.Plan(&a, true, false, 136000, tuning);
    Check(change.taken && hold.Held().node == 11, "the stop left before opens again once the next is over");
    change = hold.Plan(&c, true, false, 137000, tuning);
    Check(change.ended == StopEnd::Done && change.endedNode == 11 && change.taken && hold.Held().node == 13 &&
              hold.Left() == 11,
          "a plan that leads elsewhere ends the stop as done and holds its own first stop");
    Check(hold.Tick(137000 + 119999, tuning).ended == StopEnd::None &&
              hold.Tick(137000 + 120000, tuning).ended == StopEnd::Bound,
          "a stop of no planned minutes ends at WaitSeconds");
    Check(!hold.Plan(&c, true, false, 400000, tuning).taken && hold.Left() == 13, "the stop just left takes nothing");
    change = hold.Plan(nullptr, true, false, 400000, tuning);
    Check(!change.taken && change.reopened && !hold.Left(),
          "an empty plan takes nothing and opens the stop left again (the group's work may lie only there)");
    Check(!hold.Plan(nullptr, true, false, 400000, tuning).reopened, "and reopens nothing twice");
    QuestOrder const none = Order(0, 1.0f, 1.0f);
    Check(!hold.Plan(&none, true, false, 400000, tuning).taken, "an order at no node takes nothing");
    change = hold.Plan(&b, false, false, 401000, tuning);
    Check(change.taken && hold.Tick(401000, tuning).ended == StopEnd::Done, "a stop nobody works ends at once");
    change = hold.Plan(nullptr, false, false, 402000, tuning, false);
    Check(!change.reopened && hold.Left() == 12, "a plan that left away members out (after a wait) reopens nothing");
    change = hold.Plan(nullptr, false, false, 402000, tuning);
    Check(change.reopened && !hold.Left(), "the left stop opens again on an empty plan");
    change = hold.Plan(&b, true, false, 403000, tuning);
    Check(change.taken && hold.Held().node == 12, "and the next plan may hold it again");
    change = hold.Plan(nullptr, true, false, 404000, tuning);
    Check(change.ended == StopEnd::Done && !change.reopened && hold.Left() == 12,
          "an empty plan that ends the held stop keeps it shut (its plan was built with that stop held)");
    hold.Reset();
    Check(!hold.Held().Held() && !hold.Left(), "a new roster holds nothing and leaves nothing shut");

    // CN.71: the plan of a lesson visit (`b` is the stop behind it)
    Hold visits;
    visits.Plan(&a, true, false, 1000, tuning);
    change = visits.Plan(&b, true, false, 2000, tuning, true, true);
    Check(change.ended == StopEnd::Done && change.endedNode == 11 && !change.taken && !change.turned &&
              !visits.Held().Held() && visits.Left() == 11,
          "a lesson visit ends the stop and takes none (mutant: the stop behind it is held)");
    change = visits.Plan(nullptr, true, false, 3000, tuning, true, true);
    Check(!change.reopened && visits.Left() == 11, "nor does it open the stop left again");
    change = visits.Plan(&b, true, false, 4000, tuning, true, true);
    Check(!change.turned && !change.taken, "a second plan of the visit with the same stop behind it turns nothing");
    Hold same = visits;
    change = same.Plan(&b, true, false, 5000, tuning);
    Check(change.taken && !change.turned && same.Held().node == 12, "the plan after the visit holds its stop");
    change = same.Plan(&c, true, false, 6000, tuning);
    Check(change.taken && !change.turned, "a held stop that ends is no turn");
    change = visits.Plan(&c, true, false, 5000, tuning);
    Check(change.taken && change.turned && visits.Held().node == 13,
          "a plan after the visit that holds another stop than the visit's plan led to has turned from it");
}

QuestRecord Record(std::uint32_t id, std::uint32_t kills, std::uint32_t items)
{
    QuestRecord quest;
    quest.id = id;
    QuestObjective kill;
    kill.kind = ObjectiveKind::Kill;
    kill.count = kills;
    kill.poiIndex = 0;
    QuestObjective item;
    item.kind = ObjectiveKind::Item;
    item.count = items;
    item.poiIndex = Planner::POI_FIRST_ITEM;
    quest.objectives = {kill, item};
    return quest;
}

struct Inputs
{
    Planner::Snapshot snapshot;
    Planner::Goals::Situation situation;
};

// A member with quests 100 (5 kills, 3 items), 200 (2 kills, 1 item) and 300 (not in the index)
Inputs KeyMember()
{
    Inputs inputs;
    inputs.snapshot.level = 20;
    inputs.snapshot.position = {0, -9000.0f, 400.0f, 50.0f};
    inputs.snapshot.zone = 12;
    inputs.snapshot.quests.resize(3);
    inputs.snapshot.quests[0].quest = 100;
    inputs.snapshot.quests[0].counters[0] = 1;
    inputs.snapshot.quests[1].quest = 200;
    inputs.snapshot.quests[2].quest = 300;
    inputs.situation.givenUpQuests = {400};
    inputs.situation.remembered.dry = {5};
    return inputs;
}

std::uint64_t KeyOf(Inputs const& inputs, QuestIndex const* index)
{
    return Planner::QuestGroupKey::InputsKey(inputs.snapshot, inputs.situation, index);
}

QuestSlot* SlotOf(Inputs& inputs, std::uint32_t quest)
{
    for (QuestSlot& slot : inputs.snapshot.quests)
        if (slot.quest == quest)
            return &slot;
    return nullptr;
}

// A change of a member's inputs; apply answers whether it changed anything
struct Edit
{
    std::function<bool(Inputs&)> apply;
    std::string what;
};

std::vector<Edit> Walks()
{
    // Credits that leave the objective open: a kill below 4 of 5, an item below 2 of 3
    return {
        {[](Inputs& in) { return (in.snapshot.position.x += 450.0f) != 0.0f; }, "a walk"},
        {[](Inputs& in) { return (in.snapshot.position.y -= 1200.0f) != 0.0f; }, "a long walk"},
        {[](Inputs& in) { return ++in.snapshot.area != 0; }, "a new subzone"},
        {[](Inputs& in)
         {
             QuestSlot* const slot = SlotOf(in, 100);
             return slot && slot->counters[0] < 4 && ++slot->counters[0];
         },
         "a kill short of the count"},
        {[](Inputs& in)
         {
             QuestSlot* const slot = SlotOf(in, 100);
             return slot && slot->items[0] < 2 && ++slot->items[0];
         },
         "an item short of the count"},
        {[](Inputs& in)
         {
             QuestSlot* const slot = SlotOf(in, 300);
             return slot && ++slot->counters[1];
         },
         "a counter of a quest the index lacks"},
        {[](Inputs& in) { return ++in.situation.fieldOrderNode != 0; }, "the running order's node"},
        {[](Inputs& in)
         {
             in.situation.underWay = {QuestOrderWord::Field, in.situation.underWay.node + 1};
             return true;
         },
         "the stop under way"},
        {[](Inputs& in) { return (in.snapshot.takenMs += 5000) != 0; }, "the snapshot's time"},
        {[](Inputs& in) { return in.situation.bags.sellableSlots && ++in.situation.bags.sellableSlots; },
         "another sellable stack (WS18g: the due errands alone count)"},
    };
}

// Each only adds to what it changes, so no two undo each other
std::vector<Edit> Marks()
{
    return {
        {[](Inputs& in) { return ++in.snapshot.level != 0; }, "a level"},
        {[](Inputs& in) { return ++in.snapshot.position.map != 0; }, "a map"},
        {[](Inputs& in) { return ++in.snapshot.zone != 0; }, "a zone"},
        {[](Inputs& in)
         {
             QuestSlot* const slot = SlotOf(in, 100);
             return slot && slot->counters[0] < 5 && (slot->counters[0] = 5);
         },
         "a kill objective done"},
        {[](Inputs& in)
         {
             QuestSlot* const slot = SlotOf(in, 100);
             return slot && slot->items[0] < 3 && (slot->items[0] = 3);
         },
         "an item objective done"},
        {[](Inputs& in)
         {
             QuestSlot* const slot = SlotOf(in, 200);
             return slot && !slot->state && (slot->state = Planner::QuestPlan::SLOT_COMPLETE);
         },
         "a quest complete"},
        {[](Inputs& in)
         {
             QuestSlot* const slot = SlotOf(in, 300);
             return slot && !slot->state && (slot->state = 2);
         },
         "the state of a quest the index lacks"},
        {[](Inputs& in)
         { return std::erase_if(in.snapshot.quests, [](QuestSlot const& s) { return s.quest == 300; }); },
         "a quest gone"},
        {[](Inputs& in)
         {
             in.snapshot.quests.push_back({500});
             return true;
         },
         "a quest taken"},
        {[](Inputs& in)
         {
             in.situation.givenUpQuests.push_back(401);
             return true;
         },
         "a quest given up"},
        {[](Inputs& in)
         {
             in.situation.setAsideQuests.push_back(402);
             return true;
         },
         "a quest set aside"},
        {[](Inputs& in)
         {
             in.situation.companyQuests.push_back(403);
             return true;
         },
         "a quest that wants company (QC8)"},
        {[](Inputs& in)
         {
             in.situation.remembered.dry.push_back(6);
             return true;
         },
         "a dry node"},
        {[](Inputs& in)
         {
             in.situation.remembered.shut.push_back(7);
             return true;
         },
         "a shut node"},
        {[](Inputs& in)
         {
             in.situation.remembered.emptied.push_back({8, 30.0f});
             return true;
         },
         "an emptied node"},
        {[](Inputs& in)
         {
             in.situation.remembered.danger.push_back({9, 100, 22});
             return true;
         },
         "a danger entry"},
        {[](Inputs& in)
         {
             in.snapshot.bagSlots = 16;
             in.snapshot.bagFree = 0;
             in.situation.bags.sellableSlots = 3;
             return true;
         },
         "a sale due (WS18g)"},
        {[](Inputs& in) { return !in.situation.training.due && (in.situation.training.due = true); },
         "a training due (WS18g)"},
        {[](Inputs& in)
         {
             bool const was = static_cast<bool>(in.situation.sickSafePlace);
             in.situation.sickSafePlace = [](std::uint32_t, float, float, std::uint32_t, std::uint32_t)
             { return true; };
             return !was;
         },
         "sickness"},
        {[](Inputs& in)
         {
             in.situation.onlyQuest = 100;
             return true;
         },
         "a quest the member was told to do (CN.74)"},
    };
}

void KeyStable()
{
    QuestIndex index;
    index.quests = {Record(100, 5, 3), Record(200, 2, 1)};
    Inputs const base = KeyMember();
    std::uint64_t const key = KeyOf(base, &index);
    Check(key == KeyOf(base, &index), "the key is a function of the inputs");
    for (Edit const& walk : Walks())
    {
        Inputs moved = base;
        walk.apply(moved);
        Check(KeyOf(moved, &index) == key, "no new plan for " + walk.what);
    }
    for (Edit const& mark : Marks())
    {
        Inputs marked = base;
        Check(mark.apply(marked) && KeyOf(marked, &index) != key, "a new plan for " + mark.what);
    }
    Inputs credited = base;
    credited.snapshot.quests[0].counters[0] = 5;
    Inputs finished = credited;
    finished.snapshot.quests[0].counters[0] = 7;
    Check(KeyOf(credited, &index) == KeyOf(finished, &index), "credits past a done objective ask nothing");
    Check(KeyOf(credited, nullptr) == KeyOf(base, nullptr), "without the index a quest counts by its state alone");
    Check(KeyOf(base, &index) != KeyOf(base, nullptr), "the index's view is part of the key");
}

// Questing classic QC8 (QC.4): a quest that wants company is no work for a lone bot and ordinary work in a group, so
// the shared plan gains by it; one the bot was told to do is worked alone too
void CompanyRule()
{
    Planner::Goals::Situation situation;
    situation.companyQuests = {5, 9};
    auto const waits = [&situation](std::uint32_t quest, std::uint32_t groupSize)
    { return Planner::Goals::WaitsForCompany(situation, quest, groupSize); };
    Check(waits(5, 0) && waits(9, 1) && !waits(7, 0), "company: a lone bot leaves the marked quests and no other");
    Check(!waits(5, 2) && !waits(9, 4), "company: a group ends the wait");
    situation.onlyQuest = 5;
    Check(!waits(5, 0) && waits(9, 0), "company: a quest the bot was told to do does not wait");
}

// Invariant 7: every change of a member that is walking or a credit short of its objective leaves the key, every
// change the plan reads changes it, over generated members, in any order and any number at once
void KeySearch()
{
    QuestIndex index;
    index.quests = {Record(100, 5, 3), Record(200, 2, 1)};
    std::mt19937 random{SEED + 7};
    auto const number = [&random](std::uint32_t low, std::uint32_t high)
    { return std::uniform_int_distribution<std::uint32_t>(low, high)(random); };
    std::vector<Edit> const walks = Walks();
    std::vector<Edit> const marks = Marks();
    std::size_t broken = 0;
    std::size_t marked = 0;
    for (int run = 0; run < SEARCHES; ++run)
    {
        Inputs inputs = KeyMember();
        inputs.snapshot.level = static_cast<std::uint8_t>(number(1, 79));
        inputs.snapshot.quests[0].counters[0] = static_cast<std::uint16_t>(number(0, 2));
        Inputs const before = inputs;
        std::uint32_t const steps = number(1, 6);
        bool mark = false;
        for (std::uint32_t step = 0; step < steps; ++step)
        {
            if (number(0, 3))
                walks[number(0, static_cast<std::uint32_t>(walks.size()) - 1)].apply(inputs);
            else
                mark |= marks[number(0, static_cast<std::uint32_t>(marks.size()) - 1)].apply(inputs);
        }
        marked += mark;
        broken += (KeyOf(inputs, &index) != KeyOf(before, &index)) != mark;
    }
    Check(!broken, "walks and open counters keep the key, what the plan reads changes it");
    Check(marked > SEARCHES / 4 && marked < SEARCHES, "the key search mixes both");
    std::printf("key search: %d runs, %zu marked, %zu broken\n", SEARCHES, marked, broken);
}

// Invariants 8 and 9 over generated groups' events: plans that lead to the held stop or elsewhere (and late plans of a
// stop already over), present and away work, failed orders, ticks, new rosters, at times across the clock's wrap. The
// harness keeps its own 64-bit time
void HoldSearch()
{
    Generator generate;
    std::size_t ends[5]{};
    std::size_t broken[6]{};
    std::size_t refused = 0;
    std::size_t wrapped = 0;
    for (int run = 0; run < SEARCHES; ++run)
    {
        Tuning tuning = run % 2 ? generate.Any() : Tuning{};
        tuning.WaitSeconds = std::min<std::uint32_t>(tuning.WaitSeconds, 600);
        std::uint64_t clock = run % 3 ? generate.Number(0, 1000000) : 0xffffffffull - generate.Number(0, 4000000);
        Hold hold;
        std::uint64_t begun = 0;
        std::uint64_t span = 0;
        std::optional<std::uint64_t> waitBegun;
        std::uint32_t lastEnded = 0;
        bool lastHere = false;
        bool lastPresent = false;
        bool lastAway = false;
        for (int event = 0; event < HOLD_EVENTS; ++event)
        {
            std::uint32_t const step = generate.Number(0, 9);
            clock += step < 6 ? generate.Number(0, 30000) : step < 9 ? generate.Number(0, 400000) : 3600000;
            std::uint32_t const now = static_cast<std::uint32_t>(clock);
            std::uint32_t const held = hold.Held().node;
            std::uint32_t const kind = generate.Number(0, 19);
            Hold::Change change;
            bool planned = false;
            bool failedHere = false;
            if (kind < 10)
            {
                std::uint32_t const pick = generate.Number(0, NODES + 2);
                // A late plan: the stop just over leads it, as a job asked before the end
                std::uint32_t const node = pick == NODES + 1 ? lastEnded : pick == NODES + 2 ? held : pick;
                QuestOrder const order = Order(node, static_cast<float>(generate.Number(0, 40)) / 2.0f,
                                               static_cast<float>(generate.Number(0, 40)) / 2.0f);
                bool const none = !generate.Number(0, 15);
                lastPresent = generate.Number(0, 2) != 0;
                lastAway = generate.Number(0, 1) != 0;
                lastHere = !none && held && node == held;
                bool const lesson = !generate.Number(0, 7);
                refused += !none && node && node == hold.Left() && !held;
                change = hold.Plan(none ? nullptr : &order, lastPresent, lastAway, now, tuning, true, lesson);
                broken[2] += lesson && (change.taken || change.reopened);
                planned = true;
            }
            else if (kind < 13)
            {
                std::uint32_t const node = generate.Number(0, 1) ? held : generate.Number(1, NODES);
                failedHere = held && node == held;
                change = hold.Failed(node, now, tuning);
            }
            else if (kind < 19)
                change = hold.Tick(now, tuning);
            else
            {
                hold.Reset();
                lastEnded = 0;
                continue;
            }

            if (change.ended != StopEnd::None)
            {
                ++ends[static_cast<int>(change.ended)];
                std::uint64_t const elapsed = clock - begun;
                // 8: every stop ends within its bound, and no reason before its time
                broken[0] += change.ended == StopEnd::Bound && elapsed < span;
                broken[0] += change.ended == StopEnd::Waited &&
                             (!waitBegun || clock - *waitBegun < tuning.WaitSeconds * 1000ull);
                broken[1] += change.ended == StopEnd::Failed && !failedHere;
                broken[1] += change.ended == StopEnd::Done && planned && lastHere && (lastPresent || lastAway);
                broken[1] += change.endedNode != held;
                lastEnded = change.endedNode;
                waitBegun.reset();
                wrapped += (begun >> 32) != (clock >> 32);
            }
            // An empty plan reopens the stop left: only with nothing held, no end in the same change and nothing left
            broken[2] += change.reopened && (hold.Left() || hold.Held().Held() || change.ended != StopEnd::None);
            if (change.reopened)
                lastEnded = 0;
            if (change.taken)
            {
                // 9: a stop that is over is not the next stop held
                broken[2] += !hold.Held().node || hold.Held().node == lastEnded || hold.Held().node == change.endedNode;
                begun = clock;
                span = hold.Held().boundMs - hold.Held().begunMs;
                waitBegun.reset();
            }
            broken[3] += !change.taken && hold.Held().node != (change.ended != StopEnd::None ? 0 : held);
            if (hold.Held().Held())
            {
                // 8: held now means within its bound, and a wait within WaitSeconds
                broken[4] += clock - begun >= span;
                if (hold.WaitFromMs() && !waitBegun)
                    waitBegun = clock;
                if (!hold.WaitFromMs())
                    waitBegun.reset();
                // A wait begun at the clock's 0 is stamped 1: one millisecond late at most
                broken[4] += waitBegun && clock - *waitBegun > tuning.WaitSeconds * 1000ull;
            }
            // StopOver's done and waited are WS13b's moving on: nobody present has work there, and nobody away has
            // any or the wait lasted WaitSeconds
            bool const work = generate.Number(0, 1) != 0;
            bool const away = generate.Number(0, 1) != 0;
            std::uint32_t const waited = generate.Number(0, 1200);
            StopEnd const over =
                StopOver({QuestOrderWord::Field, 1, 0, 0xffffffffu}, {work, away, false, waited}, 0, tuning);
            broken[5] += (over == StopEnd::Done || over == StopEnd::Waited) !=
                         (!work && (!away || waited >= tuning.WaitSeconds));
        }
    }

    Check(!broken[0], "every stop ends within its bound, a wait within WaitSeconds, no reason early");
    Check(!broken[1], "each end has its cause: a failed order there, nobody's work there, the held stop");
    Check(!broken[2], "a stop that is over is not the next stop held");
    Check(!broken[3], "a stop is held until it is over");
    Check(!broken[4], "no held stop outlives its bound, no wait its WaitSeconds");
    Check(!broken[5], "done and waited are the moving on of WS13b's wait");
    Check(ends[1] && ends[2] && ends[3] && ends[4] && refused && wrapped,
          "the search ends stops by every reason, refuses late plans and crosses the clock's wrap");
    std::printf(
        "hold search: %d runs, ends done %zu failed %zu waited %zu bound %zu, late plans refused %zu, wraps %zu\n",
        SEARCHES, ends[1], ends[2], ends[3], ends[4], refused, wrapped);
}
}  // namespace

// WS17e: a level-10 ordinary bot at the login prior and full health; a danger entry above one of them, below a pair
EliteQuest::Fighter Fresh(std::uint32_t worth = 0) { return {worth, 100, 10}; }

void PartyTable()
{
    Tuning const tuning;
    std::vector<EliteQuest::Fighter> const one{Fresh()};
    std::vector<EliteQuest::Fighter> const two{Fresh(), Fresh()};
    Planner::DangerNode const above{3, EliteQuest::FightStrength(one).Ours() + 1, 10};
    EliteQuest::Foe const eliteUp{12, static_cast<std::uint8_t>(AwarenessRules::Rank::Elite)};
    EliteQuest::Foe const eliteFar{16, static_cast<std::uint8_t>(AwarenessRules::Rank::Elite)};
    Check(PartyReady({}, {}) && PartyReady(one, {}), "party: no foe, ready");
    Check(!PartyReady({}, {above, std::nullopt}) && !PartyReady({}, {std::nullopt, eliteUp}),
          "party: nobody at the spot is never ready against a foe");
    Check(!PartyReady(one, {above, std::nullopt}) && PartyReady(two, {above, std::nullopt}),
          "party: a danger entry above one member waits for the second");
    Check(!PartyReady(one, {std::nullopt, eliteUp}) && PartyReady(two, {std::nullopt, eliteUp}),
          "party: an elite two levels up waits for the second");
    Check(PartyReady(two, {above, eliteUp}) && !PartyReady(two, {above, eliteFar}),
          "party: both foes: ready only when the members hold against both");
    std::vector<EliteQuest::Fighter> hurt{Fresh(), Fresh()};
    hurt[1].healthPct = 20;
    Check(!PartyReady(hurt, {std::nullopt, eliteUp}), "party: a hurt member counts less: not ready");
    std::uint32_t const waitMs = tuning.WaitSeconds * 1000u;
    Check(!PartyWaitOver(0, waitMs * 3, tuning), "party: no wait begun is never over");
    Check(!PartyWaitOver(5000, 5000 + waitMs - 1, tuning) && PartyWaitOver(5000, 5000 + waitMs, tuning),
          "party: the wait is over after WaitSeconds");
    std::uint32_t const late = 0xFFFFFFFFu - 1000u;
    Check(!PartyWaitOver(late, late + waitMs - 1, tuning) && PartyWaitOver(late, late + waitMs, tuning),
          "party: the wait counts across the clock's wrap");
    // WS20e2: the party take's reason (PartyTakeOf): the member's memory names no foe at the node, the member alone
    // holds the foe, or only the members with it hold it
    Planner::DangerNode const below{3, EliteQuest::FightStrength(one).Ours() / 2, 10};
    Check(PartyTakeOf(one[0], {}) == PartyTake::Unnamed, "party take: no foe named: unnamed");
    Check(PartyTakeOf(one[0], {below, std::nullopt}) == PartyTake::Alone, "party take: a foe one holds: alone");
    Check(PartyTakeOf(one[0], {above, std::nullopt}) == PartyTake::Ready, "party take: a danger above one: ready");
    Check(PartyTakeOf(one[0], {std::nullopt, eliteUp}) == PartyTake::Ready, "party take: an elite above one: ready");
    Check(PartyTakeOf(one[0], {below, eliteUp}) == PartyTake::Ready, "party take: alone only when it holds both");
    Check(PartyTakeOf(hurt[1], {below, std::nullopt}) != PartyTake::Unnamed,
          "party take: a named foe is never unnamed");
    Check(std::string(PartyTakeWord(PartyTake::Unnamed)) == "unnamed" &&
              std::string(PartyTakeWord(PartyTake::Alone)) == "alone" &&
              std::string(PartyTakeWord(PartyTake::Ready)) == "ready",
          "party take: the row's words");
}

enum class PartyMutant : std::uint8_t
{
    None,
    AwayCounts,  // the strength of the members not at the spot counts
    NoReady,     // a member begins its fight with nobody else there
    NoWaitOver   // a missing member is waited for without end
};

struct PartyCounts
{
    std::size_t runs{0};
    std::size_t begun{0};
    std::size_t dropped{0};
    std::size_t waited{0};    // a missing member set away by PartyWaitOver
    std::size_t awayHeld{0};  // a wait or drop where the members away would have made the party hold
    std::size_t unready{0};   // 10: a fight begun while those at the spot do not hold
    std::size_t overWait{0};  // 11: a never-arriving member held the stop past WaitSeconds
    std::string first;
};

// The harness's own rule: the members at the spot hold against each foe, straight from FightStrength
bool OwnHolds(std::vector<EliteQuest::Fighter> const& atSpot, PartyFoe const& foe)
{
    EliteQuest::Party const party = EliteQuest::FightStrength(atSpot);
    bool const danger = !foe.danger || EliteQuest::HoldsStrength(party, foe.danger->strength, foe.danger->level);
    bool const elite = !foe.elite || EliteQuest::Holds(party, *foe.elite);
    return danger && elite;
}

PartyCounts PartyRuns(PartyMutant mutant, std::size_t runs)
{
    Generator generate;
    PartyCounts counts;
    for (std::size_t run = 0; run < runs; ++run)
    {
        Tuning tuning;
        tuning.WaitSeconds = generate.Number(5, 120);
        std::uint32_t const base = run % 3 ? generate.Number(1, 1u << 30) : 0xFFFFFFFFu - generate.Number(0, 60000);
        std::size_t const size = generate.Number(2, 4);
        std::vector<EliteQuest::Fighter> fighters;
        std::vector<int> arrival;
        bool never = false;
        for (std::size_t i = 0; i < size; ++i)
        {
            fighters.push_back({generate.Number(100, 400), static_cast<std::uint8_t>(generate.Number(50, 100)),
                                static_cast<std::uint8_t>(generate.Number(9, 11))});
            arrival.push_back(!i ? 0 : generate.Number(0, 3) ? static_cast<int>(generate.Number(0, 40)) : -1);
            never = never || arrival.back() < 0;
        }
        EliteQuest::Party const all = EliteQuest::FightStrength(fighters);
        PartyFoe foe;
        std::uint32_t const kind = generate.Number(0, 2);
        if (kind != 1)
            foe.danger = Planner::DangerNode{
                1, static_cast<std::uint32_t>(all.Ours() * (0.3 + 0.9 * generate.Number(0, 1000) / 1000.0)), all.level};
        if (kind != 0)
            foe.elite = EliteQuest::Foe{static_cast<std::uint8_t>(10 + generate.Number(0, 5)),
                                        static_cast<std::uint8_t>(generate.Number(0, 1))};
        ++counts.runs;
        std::vector<bool> arrived(size, false);
        std::vector<bool> away(size, false);
        std::uint32_t waitSinceMs = 0;
        int waitBegunS = -1;
        int endS = -1;
        int const lastS = static_cast<int>(tuning.WaitSeconds) + 120;
        auto const note = [&counts, run](std::string const& what)
        {
            if (counts.first.empty())
                counts.first = what + " (run " + std::to_string(run) + ")";
        };
        for (int second = 0; second <= lastS && endS < 0; ++second)
        {
            std::uint32_t const nowMs = base + static_cast<std::uint32_t>(second) * 1000u;
            std::vector<EliteQuest::Fighter> atSpot;
            std::vector<EliteQuest::Fighter> withAway;
            bool missing = false;
            for (std::size_t i = 0; i < size; ++i)
            {
                arrived[i] = arrived[i] || arrival[i] == second;
                // WS17f round 6: a member a wait marked away counts again once it stands at the spot (ReadSpot)
                if (arrival[i] == second)
                    away[i] = false;
                if (arrived[i] && !away[i])
                    atSpot.push_back(fighters[i]);
                else
                    withAway.push_back(fighters[i]);
                missing = missing || (!arrived[i] && !away[i]);
            }
            withAway.insert(withAway.end(), atSpot.begin(), atSpot.end());
            bool const ready = mutant == PartyMutant::AwayCounts ? PartyReady(withAway, foe)
                               : mutant == PartyMutant::NoReady  ? !atSpot.empty()
                                                                 : PartyReady(atSpot, foe);
            if (!atSpot.empty() && ready)
            {
                ++counts.begun;
                endS = second;
                if (!OwnHolds(atSpot, foe))
                {
                    ++counts.unready;
                    note("a fight begun with " + std::to_string(atSpot.size()) + " of " + std::to_string(size) +
                         " at the spot, who do not hold");
                }
                break;
            }
            if (missing && !waitSinceMs)
            {
                waitSinceMs = nowMs ? nowMs : 1;
                waitBegunS = second;
            }
            if (missing && mutant != PartyMutant::NoWaitOver && PartyWaitOver(waitSinceMs, nowMs, tuning))
            {
                for (std::size_t i = 0; i < size; ++i)
                    away[i] = away[i] || !arrived[i];
                ++counts.waited;
                waitSinceMs = 0;
                missing = false;
                atSpot.clear();
                for (std::size_t i = 0; i < size; ++i)
                    if (!away[i])
                        atSpot.push_back(fighters[i]);
                if (PartyReady(atSpot, foe))
                {
                    ++counts.begun;
                    endS = second;
                    counts.unready += OwnHolds(atSpot, foe) ? 0 : 1;
                    break;
                }
            }
            if (!missing)
            {
                ++counts.dropped;  // made anew for those there, the stop they cannot hold drops out
                counts.awayHeld += OwnHolds(fighters, foe) ? 1 : 0;
                endS = second;
            }
        }
        if (never && (endS < 0 || endS - waitBegunS > static_cast<int>(tuning.WaitSeconds)))
        {
            ++counts.overWait;
            note("a member that never arrives held the stop " +
                 (endS < 0 ? std::string("to the end") : std::to_string(endS - waitBegunS) + " s") + ", WaitSeconds " +
                 std::to_string(tuning.WaitSeconds));
        }
    }
    return counts;
}

// WS17f round 8: the first spot's aim: a group stop's spot at the member's drawn wait place (else where it stands), a
// party stop's where the member stands, out of the foe's reach (mutant: the drawn place at a party stop too). Round 10:
// the aim's height goes with its point (the drawn place's, else the member's own)
void SpotAims()
{
    using Planner::QuestGroupRules::FirstSpotAim;
    auto const at = [](Planner::QuestGroupRules::SpotAim const aim, float x, float y, float z)
    { return aim.x == x && aim.y == y && aim.z == z; };
    bool const group = at(FirstSpotAim(false, true, 1.0f, 2.0f, 3.0f, 70.0f, 80.0f, 40.0f), 1.0f, 2.0f, 3.0f) &&
                       at(FirstSpotAim(false, false, 1.0f, 2.0f, 3.0f, 70.0f, 80.0f, 40.0f), 70.0f, 80.0f, 40.0f);
    bool const party = at(FirstSpotAim(true, true, 1.0f, 2.0f, 3.0f, 70.0f, 80.0f, 40.0f), 70.0f, 80.0f, 40.0f) &&
                       at(FirstSpotAim(true, false, 1.0f, 2.0f, 3.0f, 70.0f, 80.0f, 40.0f), 70.0f, 80.0f, 40.0f);
    Check(group && party,
          "spot aim (WS17f round 8): a group stop's first spot at the drawn wait place, else where the "
          "member stands; a party stop's where the member stands, never beside the foe's spawn; the height with it");
}

// WS17f round 10: a party stop's step for a take. A ready party (the members within helpYards of the member) takes
// wherever it stands; a member not with one walks to the spot, and waits only there (run 9's fault: a ready member
// away from the spot walked to it alone)
void PartySteps()
{
    using Planner::QuestGroupRules::PartyStep;
    using Planner::QuestGroupRules::PartyStepOf;
    Check(PartyStepOf(true, true) == PartyStep::Take && PartyStepOf(true, false) == PartyStep::Take,
          "party step (round 10): a ready party takes, at the spot or away from it (the foe is its own target)");
    Check(PartyStepOf(false, false) == PartyStep::Walk,
          "party step (round 10): a member not with a ready party and away from the spot walks to it, no wait yet");
    Check(PartyStepOf(false, true) == PartyStep::Wait,
          "party step (round 10): a member not with a ready party at the spot waits there");
    std::printf("party steps: ready+at=take ready+away=take alone+away=walk alone+at=wait\n");
    // Review 2 (run 10's race): the partner took the elite and moved the spot onto it, 55 yd off; the member's next
    // look came after the partner had left its helpYards. A busy spot counts the partner there, an idle one does not
    using Planner::QuestGroupRules::WithParty;
    float const help = 30.0f;
    Check(WithParty(3.0f, 60.0f, false, help) && WithParty(3.0f, 60.0f, true, help),
          "with party (review 2): a member beside the member counts, the spot busy or not");
    Check(WithParty(55.0f, 4.0f, true, help),
          "with party (review 2): a partner at a busy spot counts from afar (the member follows, no lone walk)");
    Check(!WithParty(55.0f, 4.0f, false, help),
          "with party (review 2): a partner waiting at an idle spot does not count from afar (the member walks first)");
    Check(!WithParty(45.0f, 35.0f, true, help) && !WithParty(31.0f, 31.0f, false, help),
          "with party (review 2): a member near neither the member nor the spot is missing");
    bool const race = PartyStepOf(WithParty(55.0f, 4.0f, true, help), false) == PartyStep::Take &&
                      PartyStepOf(WithParty(55.0f, 4.0f, false, help), false) == PartyStep::Walk;
    Check(race, "with party (review 2): run 10's late look takes with the partner at the busy spot, else walks");
    // Map chunks 2 MD4a: a member beyond the reach is missing, so the party waits for it, unless the board has it away
    // (mutants: a far member skipped by the reach test alone; the board's mark not asked)
    using Planner::QuestGroupRules::PartyMate;
    using Planner::QuestGroupRules::PartyMateOf;
    Check(PartyMateOf(true, false, false) == PartyMate::Missing,
          "party mate (MD4a): a far member on the map, not away on the board, is missing (the party waits)");
    Check(PartyMateOf(true, false, true) == PartyMate::Out,
          "party mate (MD4a): a far member the board has away is left out (the take starts without waiting)");
    Check(PartyMateOf(true, true, false) == PartyMate::Read && PartyMateOf(true, true, true) == PartyMate::Out,
          "party mate (MD4a): in reach the member is read, dead or in an interlude it is left out");
    Check(PartyMateOf(false, false, false) == PartyMate::Out && PartyMateOf(false, false, true) == PartyMate::Out,
          "party mate (MD4a): on another map it is left out");
    // WS18e-b (party-away-lead): a held stop the plan did not mark for the party is one once the member's memory holds
    // its danger entry (its own look left the foe there), so its party wait comes before the judgement's end
    using Planner::QuestGroupRules::PartyStop;
    Check(PartyStop(true, false) && PartyStop(false, true) && PartyStop(true, true) && !PartyStop(false, false),
          "party stop (WS18e-b): the plan's mark or a danger entry the member learned at the stop asks the party "
          "step; neither, the member's own judgement decides as at any stop");
    // WS18e (WS.56): a member beside a mate's fight joins it; the foe of a mate beyond helpYards is not its fight
    using Planner::QuestGroupRules::AssistFoe;
    using Planner::QuestGroupRules::AssistPick;
    Check(!AssistPick(std::span<AssistFoe const>{}, help), "assist (WS18e): no mate in a fight, nothing to join");
    std::vector<AssistFoe> foes{{31.0f, 5.0f}, {12.0f, 25.0f}, {30.0f, 18.0f}};
    std::optional<std::size_t> const pick = AssistPick(foes, help);
    Check(pick && *pick == 2,
          "assist (WS18e): of the mates within helpYards (30 yd counts) the nearest foe, a nearer "
          "foe of a mate beyond helpYards left");
    foes[2].mateYards = 30.5f;
    Check(AssistPick(foes, help) == std::optional<std::size_t>(1),
          "assist (WS18e): with that mate beyond helpYards too, the foe of the one beside");
    foes = {{40.0f, 3.0f}, {35.0f, 2.0f}};
    Check(!AssistPick(foes, help), "assist (WS18e): every mate in a fight beyond helpYards, nothing to join");
    foes = {{10.0f, 8.0f}, {20.0f, 8.0f}};
    Check(AssistPick(foes, help) == std::optional<std::size_t>(0), "assist (WS18e): of equally near foes the first");
    std::printf("with party: beside=yes busy-spot=yes idle-spot-afar=no neither=no\n");
}

void PartyWalk()
{
    constexpr std::size_t RUNS = 4000;
    PartyCounts const counts = PartyRuns(PartyMutant::None, RUNS);
    std::printf("party: runs=%zu begun=%zu dropped=%zu waited=%zu away-would-hold=%zu\n", counts.runs, counts.begun,
                counts.dropped, counts.waited, counts.awayHeld);
    Check(counts.unready == 0, "party (WS17e 10): no fight begins while the members at the spot do not hold; " +
                                   std::to_string(counts.unready) + " counterexamples " + counts.first);
    Check(counts.overWait == 0,
          "party (WS17e 11): a member that never arrives holds the stop no longer than "
          "WaitSeconds; " +
              std::to_string(counts.overWait) + " counterexamples " + counts.first);
    Check(counts.begun > RUNS / 4 && counts.dropped > RUNS / 20 && counts.waited > RUNS / 20 && counts.awayHeld > 0,
          "party: runs begin fights, drop stops, wait members out, and an away member's strength would have held");
    struct Expect
    {
        PartyMutant mutant;
        char const* name;
        std::size_t PartyCounts::* caught;
    };
    for (Expect const& expect : {Expect{PartyMutant::AwayCounts, "away-counts", &PartyCounts::unready},
                                 Expect{PartyMutant::NoReady, "no-ready", &PartyCounts::unready},
                                 Expect{PartyMutant::NoWaitOver, "no-wait-over", &PartyCounts::overWait}})
    {
        PartyCounts const broken = PartyRuns(expect.mutant, RUNS / 4);
        std::printf("party mutant %s: unready=%zu over-wait=%zu\n", expect.name, broken.unready, broken.overWait);
        Check(broken.*expect.caught > 0, std::string("party: the mutant ") + expect.name + " is caught");
    }
}

// Groups and guilds WS17d (WS.47, WS.51): the fit of a newcomer, and what it moves in the join. Prints the picks
void FitTable()
{
    Tuning const tuning = Pinned();
    constexpr std::uint8_t WARRIOR = 1, PALADIN = 2, PRIEST = 5, MAGE = 8, DRUID = 11;
    Seat const arms{WARRIOR, 1, false}, fury{WARRIOR, 2, false}, prot{WARRIOR, 3, false};
    Seat const holy{PRIEST, 2, true}, shadow{PRIEST, 3, false}, mage{MAGE, 1, false}, resto{DRUID, 3, true};
    Seat const retribution{PALADIN, 3, false}, holyPaladin{PALADIN, 1, true};
    auto const fit = [&tuning](Seat const& newcomer, std::vector<Seat> const& group)
    { return Fit(newcomer, group, tuning); };

    // A lone arms warrior asks: a priest, a second warrior and a mage
    std::vector<Seat> const lone{arms};
    Check(fit(holy, lone) == 10, "a healing spec while the group has none: +10");
    Check(fit(mage, lone) == 5, "a class not in the group: +5");
    Check(fit(arms, lone) == -5, "the same class and spec: -5");
    Check(fit(prot, lone) == 0 && fit(fury, lone) == 0, "a class present in another spec: 0");
    Check(fit(shadow, lone) == 5, "a priest without healing is a new class: +5, no healing bonus");
    Check(fit(holyPaladin, lone) == 10, "a healer has no second bonus for its class");
    {
        struct Pick
        {
            char const* name;
            Seat seat;
            int points;
        };
        std::vector<Pick> picks{
            {"priest", holy, fit(holy, lone)}, {"warrior", arms, fit(arms, lone)}, {"mage", mage, fit(mage, lone)}};
        std::stable_sort(picks.begin(), picks.end(), [](Pick const& a, Pick const& b) { return a.points > b.points; });
        std::printf("fit: asked by warrior:");
        for (Pick const& pick : picks)
            std::printf(" %s=%+d", pick.name, pick.points);
        std::printf(" -> picks %s, %s, %s\n", picks[0].name, picks[1].name, picks[2].name);
        Check(std::string(picks[0].name) == "priest" && std::string(picks[1].name) == "mage" &&
                  std::string(picks[2].name) == "warrior",
              "a priest, then the mage, then the second warrior");
    }

    // A group with a healer: another healer of a new class is a new class, of the same class and spec it is the same
    std::vector<Seat> const healed{arms, holy};
    Check(fit(resto, healed) == 5, "two healers: the second is a class not in the group, +5, not +10");
    Check(fit(holy, healed) == -5 && fit(shadow, healed) == 0, "a second holy priest -5; a shadow priest 0");
    Check(fit(retribution, healed) == 5, "a paladin of a class not in the group +5");

    // A full set of one class
    std::vector<Seat> const warriors{arms, arms, prot};
    Check(
        fit(arms, warriors) == -5 && fit(fury, warriors) == 0 && fit(mage, warriors) == 5 && fit(holy, warriors) == 10,
        "a full set of one class: only another class fills the gap");
    std::printf("fit: three warriors: arms=%+d fury=%+d mage=%+d priest=%+d\n", fit(arms, warriors),
                fit(fury, warriors), fit(mage, warriors), fit(holy, warriors));

    // An unknown spec counts as the class only; an unknown class counts for nothing
    Seat const unknownSpec{WARRIOR, 0, false};
    Check(fit(unknownSpec, lone) == 0 && fit(arms, std::vector<Seat>{unknownSpec}) == 0,
          "an unknown spec of a class present is 0");
    Check(fit(Seat{}, lone) == 0 && fit(mage, {}) == 5, "an unknown class is 0; the first of a group is a new class");

    // The bound: the bonus never exceeds the stay margin
    Check(FitShare(10, 10) == 0.10f && FitShare(10, 4) == 0.04f && FitShare(-5, 3) == -0.03f &&
              FitShare(-5, 10) == -0.05f && FitShare(50, 0) == 0.0f,
          "the fit moves the bar by its points, never past the stay margin");

    // The join of a pair (WS18c, WS.57): its bar 90 % of alone, moved by the fit only down, so the fit never stops a
    // pair forming
    std::vector<Member> group{At(10.0f, 10.0f)};
    group[0].seat = arms;
    auto const asked = [&](Seat const& seat, float shared)
    {
        Member newcomer = At(shared, 10.0f);
        newcomer.seat = seat;
        return Join(newcomer, false, group, tuning);
    };
    Check(asked(holy, 8.1f) == Answer::Join && asked(holy, 7.9f) == Answer::Gain,
          "a healer joins a warrior at the pair's bar less ten points");
    Check(asked(mage, 8.4f) == Answer::Gain && asked(mage, 8.6f) == Answer::Join,
          "a mage asks the pair's bar less five points");
    Check(asked(arms, 8.9f) == Answer::Gain && asked(arms, 9.1f) == Answer::Join,
          "a second arms warrior asks the pair's bar only: the fit never stops a pair");
    Check(asked(prot, 9.1f) == Answer::Join, "another spec of the class asks the pair's bar");
    // The fit eases the newcomer's gain, never the asked member's own stay test (lab11 WS17f run 1, friend-lead: equal
    // rates, the newcomer passed its gain by the fit and the asked lone bot fell below its own margin: refused, member)
    group[0] = At(5.0f, 10.0f);
    group[0].seat = arms;
    Check(asked(holy, 10.0f) == Answer::Member, "a member below its margin refuses a newcomer whatever its fit");
    group[0] = At(10.0f, 10.0f);
    group[0].seat = arms;
    std::printf("fit: pair joins at shared 8.7 of 10.0 (bar 90%%): priest=%s mage=%s warrior=%s\n",
                Word(asked(holy, 8.7f)), Word(asked(mage, 8.7f)), Word(asked(arms, 8.7f)));
    // A third seat (bar 95 %): the fit counts both ways, never below the stay test (90 %)
    group.push_back(At(10.0f, 10.0f));
    group[1].seat = mage;
    Check(asked(arms, 9.9f) == Answer::Gain && asked(arms, 10.1f) == Answer::Join,
          "a third seat: the same class and spec asks five points more");
    Check(asked(holy, 8.9f) == Answer::Gain && asked(holy, 9.1f) == Answer::Join,
          "a third seat: a healer's ten points stop at the stay test");
    group.pop_back();
    Tuning wide = tuning;
    wide.FitHealer = 50;
    wide.StayMarginPercent = 10;
    Member priest = At(9.6f, 10.0f);
    priest.seat = holy;
    priest.shared = {8.1f, 1.0f};
    Check(Join(priest, false, group, wide) == Answer::Join && Stays(priest, wide, 2),
          "even a fit of fifty points moves the bar only by the stay margin");
    priest.shared = {7.9f, 1.0f};
    Check(Join(priest, false, group, wide) == Answer::Gain, "and a figure below that bar does not join");
}

// WS19f (WS.74): the field order's sight look, at its 2 s scans, looks at once and then once a SightSeconds
void SightLooks()
{
    Check(SightDue(0, 0, 30), "sight look: the first scan looks");
    Check(!SightDue(1000, 29999, 30) && SightDue(1000, 30000, 30), "sight look: again only after SightSeconds");
    uint32_t last = 0;
    int looks = 0;
    for (uint32_t now = 1000; now <= 121000; now += 2000)
        if (SightDue(last, last ? now - last : 0, 30))
        {
            last = now;
            ++looks;
        }
    Check(looks == 5, "sight look: two minutes of 2 s scans look 5 times at 30 s, not 61");
}

// Groups and guilds WS18h (plan 3.12 point 5): the rest hold. A member holds while a mate in reach rests, at most
// WaitSeconds a wait; the wait ends by the rest's end or by WaitSeconds and does not re-arm while the same rest goes
// on; a rest after a pause begins a new wait. Every wait ends
void RestHoldTable()
{
    Tuning tuning;
    tuning.WaitSeconds = 5;
    std::uint32_t const waitMs = 5000;
    {
        RestWait wait;
        RestAnswer const none = RestStepOf(wait, false, 1000, tuning);
        RestAnswer const begun = RestStepOf(wait, true, 2000, tuning);
        RestAnswer const held = RestStepOf(wait, true, 2000 + waitMs - 1, tuning);
        RestAnswer const over = RestStepOf(wait, true, 2000 + waitMs, tuning);
        RestAnswer const after = RestStepOf(wait, true, 2000 + waitMs * 10, tuning);
        RestAnswer const ended = RestStepOf(wait, false, 2000 + waitMs * 11, tuning);
        RestAnswer const anew = RestStepOf(wait, true, 2000 + waitMs * 12, tuning);
        Check(none.step == RestStep::Take && !none.begun && begun.step == RestStep::Hold && begun.begun &&
                  held.step == RestStep::Hold && !held.begun && over.step == RestStep::Over &&
                  after.step == RestStep::Take && ended.step == RestStep::Take && anew.step == RestStep::Hold &&
                  anew.begun,
              "rest hold: no rest takes; a rest holds, its clock begun once; WaitSeconds ends it (over) and the same "
              "rest does not re-arm it (mutant: a new wait at once); a rest after a pause waits anew");
    }
    {
        RestWait wait;
        RestStepOf(wait, true, 1000, tuning);
        RestAnswer const done = RestStepOf(wait, false, 3000, tuning);
        RestAnswer const next = RestStepOf(wait, true, 3500, tuning);
        Check(done.step == RestStep::Take && next.step == RestStep::Hold && next.begun,
              "rest hold: the mate's rest over ends the wait before WaitSeconds; another rest begins a new one");
    }
    {
        RestWait wait;
        RestStepOf(wait, true, 0, tuning);
        Check(wait.sinceMs == 1, "rest hold: a clock at 0 still starts a wait (never 0)");
        std::size_t looks = 0;
        std::uint32_t now = 0;
        while (RestStepOf(wait, true, now, tuning).step == RestStep::Hold && looks < 100)
        {
            ++looks;
            now += 1000;
        }
        Check(looks <= 6, "rest hold: a mate that never gets to full holds the member at most WaitSeconds");
    }
    {
        Tuning const defaults;
        RestWait wait;
        RestStepOf(wait, true, 1000, defaults);
        RestAnswer const next = RestStepOf(wait, true, 131000, defaults);
        Check(next.step == RestStep::Hold && next.begun,
              "rest hold: a hold not looked at for a long while (a fight between) starts anew");
    }
    // The far stop's bound (fact 7): the order that takes it brings its trip as walkMinutes, so the bound is twice the
    // trip and the stay; a plan from mid-way at the same node does not take it again
    {
        Tuning const defaults;
        Hold hold;
        QuestOrder far = Order(21, 12.0f, 3.0f);
        far.stop = Planner::QuestStopKind::Far;
        Hold::Change const taken = hold.Plan(&far, true, false, 1000, defaults);
        QuestOrder midway = Order(21, 4.0f, 3.0f);
        midway.stop = Planner::QuestStopKind::Far;
        Hold::Change const kept = hold.Plan(&midway, true, false, 60000, defaults);
        Check(taken.taken && hold.Held().boundMs == 1000 + 1800000 && !kept.taken && kept.ended == StopEnd::None &&
                  hold.Held().boundMs == 1000 + 1800000,
              "far stop: held for twice the trip and stay of the order that took it; a plan from mid-way keeps it");
        Hold::Change const failed = hold.Failed(21, 61000, defaults);
        Check(failed.ended == StopEnd::Failed && failed.endedNode == 21 && hold.Left() == 21,
              "far stop: a failed trip ends the stop failed, left behind the group");
    }
}

// Groups and guilds WS20f invariants 3, 5 and 6 (plan 3.14 point 8, decision WS.84): the plan's map, away by map, no
// plan no group, and a bot on its own far trip not free. The map rule's table, then a seeded sweep over one to three
// maps, any away mix, any asker and held map, against the rule's words
void AwayByMap()
{
    auto const map = [](std::vector<MapStand> const& stands, std::optional<std::uint32_t> held = std::nullopt)
    { return PlanMap(stands, held); };
    Check(map({{0, false, false}, {1, false, false}, {1, false, false}}) == 1 &&
              map({{0, false, false}, {0, false, false}, {1, false, true}}) == 0,
          "plan map: the map most members stand on, also against the asker's");
    Check(map({{0, false, false}, {1, false, true}}) == 1 && map({{1, false, true}, {0, false, false}}) == 1 &&
              map({{0, false, false}, {1, false, false}}) == 0 && map({{1, false, false}, {0, false, false}}) == 1,
          "plan map: at a tie the asker's, without the asker among the tied the first tied map in the members' order");
    Check(map({{0, false, false}, {0, false, false}, {1, false, false}}, 1) == 1 &&
              map({{0, false, false}, {0, false, false}, {1, true, false}}, 1) == 0 &&
              map({{0, false, false}, {0, false, false}}, 1) == 0,
          "plan map: the held stop's while a member not away stands on it, else the members' rule");
    Check(map({{0, false, false}, {1, true, false}, {1, true, false}}) == 0 &&
              map({{0, true, false}, {1, true, true}}) == 1 && map({}) == 0,
          "plan map: members away do not count unless all are away; no member, map 0");

    Check(NoPlan({}) && NoPlan(std::vector<PlanShare>{{true, true}, {false, false}}) &&
              !NoPlan(std::vector<PlanShare>{{true, true}, {false, true}}) &&
              NoPlan(std::vector<PlanShare>{{false, false}, {false, false}}),
          "no plan: the group ends when no member on the plan's map has an order, whatever those off it have");
    Check(
        !NoPlan(std::vector<PlanShare>{{false, false}, {false, false}}, true) && !NoPlan({}, true) &&
            !NoPlan(std::vector<PlanShare>{{false, true}}, true),
        "no plan (WSL3g-fix): a member waited out (left out of the plan, away with work) keeps the group (mutant: the "
        "plan after the wait ends it at once)");
    {
        // Groups-2 GR6 (the WSL3g landing's note): a roster change clears the waited-out mark with the others. Waited
        // out, a new roster, away again (no wait ended for it this time): not left out, so its work is not the
        // group's plan and the jobs take it (mutant: the roster reset keeps `waitedOut`)
        AwayMarks marks;
        marks.Seen(true, 100);
        marks.waitedOut = true;
        bool const out = marks.LeftOut();
        marks.NewRoster();
        bool const cleared = !marks.away && !marks.waitedOut && marks.awaySince == 0 && !marks.LeftOut();
        marks.Seen(true, 500);
        Check(out && cleared && marks.away && marks.awaySince == 500 && !marks.waitedOut && !marks.LeftOut() &&
                  NoPlan(std::vector<PlanShare>{{true, false}}, marks.LeftOut()),
              "away marks (GR6): waited out, a roster change, away again: not left out, the clock restarts");
        AwayMarks back;
        back.Seen(true, 10);
        back.waitedOut = true;
        bool const keeps = back.LeftOut() && back.awaySince == 10;
        back.Seen(true, 20);
        bool const stays = back.LeftOut() && back.awaySince == 10;
        back.Seen(false, 30);
        Check(keeps && stays && !back.away && !back.waitedOut && back.awaySince == 0 && !back.LeftOut(),
              "away marks (GR6): a waited-out member stays left out while away and is clean once seen back");
    }

    Tuning const tuning;
    Member member;
    member.shared = {1.0f, 10.0f};
    member.alone = {10.0f, 10.0f};
    Use const offQuest = AwayUse(Use::Quest, true);
    Check(offQuest == Use::Interlude && AwayUse(Use::Quest, false) == Use::Quest &&
              AwayUse(Use::Activity, true) == Use::Activity && AwayUse(Use::Interlude, true) == Use::Interlude,
          "away by map: a member off the map on its quest goal is away as in an interlude; an activity stays one");
    Check(Review(member, offQuest, tuning.AwaySeconds - 1, Moment::Checkpoint, tuning, 2) == Verdict::Stay &&
              Review(member, offQuest, tuning.AwaySeconds, Moment::Between, tuning, 2) == Verdict::Away &&
              Review(member, AwayUse(Use::Quest, false), tuning.AwaySeconds, Moment::Checkpoint, tuning, 2) ==
                  Verdict::Rate,
          "away by map (invariant 5): off the map past AwaySeconds the member leaves away, before it stays whatever "
          "its rates; on the map its rates decide");

    // The sweep: the rule's words over random rosters
    std::mt19937 random(20261220);
    auto const pick = [&random](int low, int high) { return std::uniform_int_distribution<int>(low, high)(random); };
    std::size_t rosters = 0;
    std::size_t off = 0;
    std::size_t ties = 0;
    std::size_t helds = 0;
    std::size_t ended = 0;
    std::string first;
    for (int r = 0; r < 4000; ++r)
    {
        int const maps = pick(1, 3);
        std::vector<MapStand> stands(static_cast<std::size_t>(pick(1, static_cast<int>(MAX_MEMBERS))));
        int const asker = pick(-1, static_cast<int>(stands.size()) - 1);
        for (std::size_t i = 0; i < stands.size(); ++i)
            stands[i] = {static_cast<std::uint32_t>(pick(0, maps - 1)), pick(0, 2) == 0, static_cast<int>(i) == asker};
        std::optional<std::uint32_t> const held =
            pick(0, 2) == 0 ? std::optional<std::uint32_t>(static_cast<std::uint32_t>(pick(0, maps))) : std::nullopt;
        ++rosters;
        bool const anyPresent = std::any_of(stands.begin(), stands.end(), [](MapStand const& s) { return !s.away; });
        auto const counts = [anyPresent](MapStand const& s) { return !s.away || !anyPresent; };
        auto const on = [&stands, &counts](std::uint32_t at)
        {
            return static_cast<std::size_t>(std::count_if(
                stands.begin(), stands.end(), [&counts, at](MapStand const& s) { return counts(s) && s.map == at; }));
        };
        std::uint32_t const chosen = PlanMap(stands, held);
        std::size_t most = 0;
        for (MapStand const& s : stands)
            most = std::max(most, counts(s) ? on(s.map) : 0);
        std::size_t tied = 0;
        for (std::uint32_t at = 0; at < 3; ++at)
            tied += on(at) == most ? 1 : 0;
        bool ok = on(chosen) > 0;
        if (held && on(*held))
        {
            ++helds;
            ok = ok && chosen == *held;
        }
        else
        {
            ok = ok && on(chosen) == most;
            if (tied > 1)
            {
                ++ties;
                auto const ask = std::find_if(stands.begin(), stands.end(),
                                              [&counts](MapStand const& s) { return s.asker && counts(s); });
                if (ask != stands.end() && on(ask->map) == most)
                    ok = ok && chosen == ask->map;
                else
                    ok = ok &&
                         chosen == std::find_if(stands.begin(), stands.end(), [&counts, &on, most](MapStand const& s)
                                                { return counts(s) && on(s.map) == most; })
                                       ->map;
            }
        }
        std::vector<PlanShare> shares;
        for (MapStand const& s : stands)
        {
            shares.push_back({s.map != chosen, pick(0, 3) != 0});
            off += s.map != chosen ? 1 : 0;
        }
        bool const ends = NoPlan(shares);
        ended += ends ? 1 : 0;
        ok = ok && ends == std::none_of(shares.begin(), shares.end(),
                                        [](PlanShare const& share) { return !share.offMap && share.ordered; });
        if (!ok && first.empty())
            first = "roster " + std::to_string(r) + ": " + std::to_string(stands.size()) + " members, chose map " +
                    std::to_string(chosen);
    }
    std::printf("info: plan map sweep: %zu rosters, %zu members off the map, %zu ties, %zu held, %zu ended\n", rosters,
                off, ties, helds, ended);
    Check(first.empty() && off > 0 && ties > 0 && helds > 0 && ended > 0,
          "plan map sweep (invariants 2, 3): the held stop's map, else the most members', the asker's at a tie; no "
          "plan for those on it ends the group" +
              (first.empty() ? std::string() : "; first: " + first));
}

// Groups-2 GR3b (GR.5): a questing purpose has a board plan or ends `no_plan`. The board's sweep every 5 s gives
// PlanBound `planned` (its entry holds a published plan); the cases are the causes GR3a's reading found or allows
void PlanBoundTable()
{
    constexpr std::uint32_t STEP = 5000;
    constexpr std::uint32_t BOUND = 600000;
    // `planned(i)` at sweep i from `start`: the sweeps at which the end is due
    auto const run = [](std::uint32_t start, std::size_t sweeps, std::function<bool(std::size_t)> const& planned)
    {
        PlanBound bound;
        std::vector<std::size_t> due;
        for (std::size_t i = 0; i < sweeps; ++i)
            if (bound.Due(planned(i), start + static_cast<std::uint32_t>(i) * STEP, BOUND))
                due.push_back(i);
        return due;
    };
    constexpr std::size_t perBound = BOUND / STEP;
    // A restored group split over maps whose build keeps failing (`failed` rises, no plan published) and a group
    // whose entry is absent (no member wrote) read the same: never planned
    std::vector<std::size_t> const never = run(1000, perBound + 2, [](std::size_t) { return false; });
    Check(never.size() == 1 && never[0] == perBound,
          "split at start / entry absent (invariants 1, 2): never planned, the end is due once, the first sweep a "
          "bound after the first that saw no plan");
    std::vector<std::size_t> const twice = run(1000, 2 * perBound + 2, [](std::size_t) { return false; });
    Check(twice.size() == 2 && twice[1] - twice[0] == perBound,
          "idempotent end (invariant 4): due at no sweep after it until another bound has passed (a refused end)");
    Check(run(1000, 3 * perBound, [](std::size_t) { return true; }).empty(),
          "group of one, or any group, that plans (invariant 3): a published plan is never ended by the bound");
    Check(run(1000, 3 * perBound, [](std::size_t i) { return i < 10 || i > perBound - 2; }).empty(),
          "a roster change (the plan goes until the members wrote again) shorter than the bound ends nothing");
    constexpr std::size_t lostAt = perBound / 2 + 5;
    std::vector<std::size_t> const again =
        run(1000, 3 * perBound, [](std::size_t i) { return i >= perBound / 2 && i < lostAt; });
    Check(again.size() == 2 && again[0] == lostAt + perBound,
          "a plan back stops the clock: lost again, the bound counts from then");
    std::vector<std::size_t> const wrapped =
        run(0xFFFFFFFFu - 2 * STEP, perBound + 2, [](std::size_t) { return false; });
    Check(wrapped.size() == 1 && wrapped[0] == perBound, "the millisecond clock's wrap counts on");
    Tuning const tuning;
    Check(tuning.PlanSeconds > tuning.WaitSeconds,
          "the bound lies beyond a stop's wait: a group waiting for a member keeps its plan meanwhile");
}

// planner-5 PY15c (PY.12): no leave for 10 s after a kill of the group; a kill inside the wait does not renew it
void KillLeaveWait()
{
    // When a leave due from `dueMs` is said (100 ms looks), with a kill every `everyMs` from `killMs` (0: none)
    auto const said = [](std::uint32_t killMs, std::uint32_t everyMs, std::uint32_t dueMs)
    {
        std::uint32_t stamp = 0;
        std::uint32_t next = killMs;
        for (std::uint32_t now = 100000; now < 200000; now += 100)
        {
            if (next && now >= next)
            {
                stamp = KillStamp(stamp, now);
                next = everyMs ? next + everyMs : 0;
            }
            if (now >= dueMs && !LeaveWaits(stamp, now))
                return now;
        }
        return 0u;
    };
    Check(said(100000, 0, 101000) == 110000, "a leave due 1 s after a kill comes at 10 s");
    Check(said(100000, 4000, 101000) == 110000, "with a kill every 4 s it still comes at 10 s");
    Check(said(0, 0, 101000) == 101000, "without a kill it comes at once");
    Check(KillStamp(0, 0) != 0, "a stamp is never 0");
    Check(LeaveWaits(0xFFFFF000u, 0x00000100u), "a wrapped clock still waits");
}

// Groups-2 GR26b (GR.19): a member is not on one continent while its group works on another. The invariant over
// generated plans, stops and trips: after any step no questing member holds a trip of its own to another continent than
// its group's stop (its share is the way to that stop). Counter-cases: on the group's own continent, with an unknown
// stop, to or from an instance nothing leaves for it
void ApartTable()
{
    using Planner::Goals::Goal;
    using Planner::Goals::GoalKind;
    auto const goal = [](GoalKind kind, std::string reason, std::uint32_t map)
    {
        Goal made;
        made.kind = kind;
        made.reason = std::move(reason);
        made.place.map = map;
        return made;
    };
    auto const errand = [&goal](Planner::Goals::ErrandPurpose purpose, std::uint32_t map)
    {
        Goal made = goal(GoalKind::Errand, {}, map);
        made.SetErrand(purpose);
        return made;
    };
    Goal const classFar = goal(GoalKind::Quest, "class_quest_other_map", 530);
    Goal const classNear = goal(GoalKind::Quest, "class_quest", 0);
    Goal const stone = errand(Planner::Goals::ErrandPurpose::BoundHearth, 1);
    Goal const sick = errand(Planner::Goals::ErrandPurpose::SickHearth, 1);
    Check(IsClassQuest(classFar) && IsClassQuest(classNear) && !IsClassQuest(goal(GoalKind::Quest, "route", 0)) &&
              !IsClassQuest(goal(GoalKind::Quest, "route_far_other_map", 1)) &&
              !IsClassQuest(goal(GoalKind::Errand, "class_quest", 1)),
          "apart: the class quest is one also with the other map's suffix (w7's bots 201 and 580)");
    Goal craft = goal(GoalKind::Quest, Planner::Goals::CRAFT_QUEST_REASON, 1);
    bool const unflagged = OwnTripMap(craft).has_value();
    craft.craftQuest = true;
    Check(OwnTripMap(craft) == 1u && !unflagged, "apart: the skill path's quest is a trip of its own (WPC45b)");
    Check(
        OwnTripMap(classFar) == 530u && OwnTripMap(stone) == 1u && OwnTripMap(sick) == 1u &&
            OwnTripMap(goal(GoalKind::Quest, "route_far_other_map", 0)) == 0u &&
            OwnTripMap(goal(GoalKind::Quest, "route_far", 1)) == 1u && !OwnTripMap(goal(GoalKind::Quest, "route", 1)) &&
            !OwnTripMap(goal(GoalKind::Quest, "route_other_map", 1)) &&
            !OwnTripMap(goal(GoalKind::Errand, "bags_full", 0)),
        "apart: a trip of its own is the class quest's, the far route's and the stone's, no share and no other errand");
    Check(JoinsApart(0u, 1u, 0) && !JoinsApart(0u, 0u, 1) && JoinsApart(0u, std::nullopt, 1) &&
              !JoinsApart(1u, std::nullopt, 1) && !JoinsApart(std::nullopt, 1u, 0) &&
              !JoinsApart(0u, std::nullopt, 369),
          "apart: a join is measured at the group's stop, without one where both stand; a bot whose trip goes to the "
          "group's continent joins");
    Check(Apart(0u, 1u) && Apart(1u, 0u) && Apart(530u, 571u) && !Apart(1u, 1u) && !Apart(std::nullopt, 1u) &&
              !Apart(1u, std::nullopt) && !Apart(369u, 0u) && !Apart(0u, 36u),
          "apart: two continents; not one, not an unknown one, not an instance's");
    Check(OwnGoal(true, true, 530u, 0u) == Verdict::Apart && OwnGoal(true, false, 530u, 0u) == Verdict::Apart &&
              OwnGoal(false, false, 1u, 0u) == Verdict::Apart,
          "apart: a trip apart leaves also when it was chosen before the join, and is no activity's word");
    Check(OwnGoal(true, true, 0u, 0u) == Verdict::Activity && OwnGoal(true, false, 0u, 0u) == Verdict::Stay &&
              OwnGoal(false, true, 0u, 0u) == Verdict::Stay &&
              OwnGoal(true, true, 530u, std::nullopt) == Verdict::Activity,
          "apart: on the group's continent, or with an unknown stop, the verdict is the old one");
    Check(std::string(Word(Verdict::Apart)) == "apart", "apart: GroupLeave's word");

    // The stop's map: the held stop's while one is held, else the newest plan's
    Tuning const tuning;
    Hold hold;
    Check(!hold.StopMap(std::nullopt) && hold.StopMap(571u) == 571u, "stop map: none held, the plan's");
    Planner::QuestOrder order;
    order.node = 11;
    order.mapId = 1;
    order.minutes = 5.0f;
    hold.Plan(&order, true, false, 1000, tuning);
    Check(hold.StopMap(0u) == 1u, "stop map: the held stop's, whatever a newer plan leads to");
    hold.Failed(11, 2000, tuning);
    Check(!hold.Held().Held() && hold.StopMap(0u) == 0u, "stop map: over, the plan's again");

    // The generator: a group's stop moves between continents, instances and unknown; members choose class quests and
    // stones anywhere, bots on such trips ask to join. Each step is followed by one tick of every member
    constexpr std::array<std::uint32_t, 6> MAPS = {0, 1, 530, 571, 36, 369};
    struct Bot
    {
        bool member{true};
        bool asMember{true};
        Goal goal;
    };
    std::mt19937 random(20261223);
    auto const pick = [&random](int low, int high) { return std::uniform_int_distribution<int>(low, high)(random); };
    auto const anyMap = [&pick, &MAPS] { return MAPS[static_cast<std::size_t>(pick(0, 5))]; };
    std::size_t apart = 0;
    std::size_t moved = 0;
    std::size_t kept = 0;
    std::size_t refused = 0;
    std::size_t joinedApart = 0;
    std::string first;
    for (int run = 0; run < 2000; ++run)
    {
        std::vector<Bot> bots(static_cast<std::size_t>(pick(2, 4)));
        std::optional<std::uint32_t> stop;
        for (int step = 0; step < 40; ++step)
        {
            Bot& bot = bots[static_cast<std::size_t>(pick(0, static_cast<int>(bots.size()) - 1))];
            int const what = pick(0, 4);
            std::uint32_t const to = anyMap();
            char const* said = "share";
            if (what == 0)
            {
                stop = pick(0, 4) ? std::optional<std::uint32_t>(to) : std::nullopt;
                said = "stop";
            }
            else if (what == 1)
            {
                constexpr std::array<char const*, 4> TRIPS = {"class_quest", "class_quest_other_map", "route_far",
                                                              "route_far_other_map"};
                bot.goal = goal(GoalKind::Quest, TRIPS[static_cast<std::size_t>(pick(0, 3))], to);
                bot.asMember = bot.member;
                said = "class";
            }
            else if (what == 2)
            {
                // The stone: asked before the cast, so the goal starts only after the leave
                Goal const home = errand(
                    pick(0, 1) ? Planner::Goals::ErrandPurpose::BoundHearth : Planner::Goals::ErrandPurpose::SickHearth,
                    to);
                if (bot.member && Apart(OwnTripMap(home), stop))
                {
                    bot.member = false;
                    ++apart;
                }
                bot.goal = home;
                bot.asMember = bot.member;
                said = "stone";
            }
            else if (what == 3 && !bot.member)
            {
                // A join while on a trip of its own, refused where its next tick would leave again. Without a stop the
                // group plans where they stand (`to`)
                if (JoinsApart(OwnTripMap(bot.goal), stop, to))
                    ++refused;
                else
                {
                    stop = stop.value_or(to);
                    joinedApart += Apart(OwnTripMap(bot.goal), stop) ? 1 : 0;
                    bot.member = true;
                    bot.asMember = false;
                }
                said = "join";
            }
            else
                bot.goal = goal(GoalKind::Quest, "route", stop.value_or(0));
            for (Bot& each : bots)
            {
                if (!each.member)
                    continue;
                std::optional<std::uint32_t> const own = OwnTripMap(each.goal);
                bool const activity = Classify(each.goal.kind, IsClassQuest(each.goal), false) == Use::Activity;
                Verdict const verdict = OwnGoal(activity, each.asMember, own, stop);
                // Told apart without Apart: two different ones of the four continents
                auto const land = [](std::optional<std::uint32_t> map)
                { return map && *map != 36 && *map != 369 ? static_cast<int>(*map) : -1; };
                bool const over = land(own) >= 0 && land(stop) >= 0 && land(own) != land(stop);
                Verdict const old = activity && each.asMember ? Verdict::Activity : Verdict::Stay;
                if (verdict != Verdict::Stay)
                    each.member = false;
                bool const ok = over ? !each.member : verdict == old;
                apart += verdict == Verdict::Apart ? 1 : 0;
                moved += verdict == Verdict::Apart && what == 0 ? 1 : 0;
                kept += each.member && own ? 1 : 0;
                if (!ok && first.empty())
                    first = "run " + std::to_string(run) + " step " + std::to_string(step) + " " + said + " own " +
                            std::to_string(land(own)) + " stop " + std::to_string(land(stop));
            }
        }
    }
    Check(first.empty(),
          "apart (invariant): no member holds a trip of its own on another continent than its group's "
          "stop; else the old verdict: " +
              first);
    Check(joinedApart == 0, "apart (invariant): no bot joins a group it would leave apart at its next tick");
    Check(apart > 1000 && moved > 100 && kept > 1000 && refused > 100,
          "apart: the generator reached leaves, stops moved away, trips kept and joins refused");
}

// CN16c: the board's rows of a member's take, by its old counters (Published's copies, the member's asked and held)
// and by the list of events. One random event list goes to both, in the board's order
struct OldRows
{
    std::uint32_t wait{0};
    std::uint32_t waitNode{0};
    bool moved{false};
    std::uint32_t stopOverNode{0};
    std::uint8_t stopOverCode{0};
};

struct OldCounters
{
    struct Copies
    {
        std::uint32_t waits{0};
        std::uint32_t moves{0};
        std::uint32_t lastWaitNode{0};
        std::uint32_t lastWaitCount{0};
        std::uint32_t stopEnds{0};
        std::uint32_t lastEndNode{0};
        std::uint8_t lastEndCode{0};
    };
    struct Member
    {
        Copies asked;
        bool askedAway{false};
        std::uint32_t heldWaits{0};
        std::uint32_t heldMoves{0};
        std::uint32_t heldEnds{0};
    };

    Copies now;  // the entry's own counts
    std::map<std::uint64_t, Member> members;

    void StopOver(std::uint32_t node, StopEnd why, std::vector<std::uint64_t> const& away)
    {
        ++now.stopEnds;
        now.lastEndNode = node;
        now.lastEndCode = static_cast<std::uint8_t>(why);
        for (std::uint64_t const guid : away)
        {
            Member& mate = members[guid];
            mate.heldEnds = now.stopEnds;
            if (why == StopEnd::Waited)
            {
                mate.heldWaits = now.waits;
                mate.heldMoves = now.moves + 1;
            }
        }
    }
    void Wait(std::uint32_t node, std::uint32_t count, std::vector<std::uint64_t> const& away)
    {
        ++now.waits;
        now.lastWaitNode = node;
        now.lastWaitCount = count;
        for (std::uint64_t const guid : away)
            members[guid].heldWaits = now.waits;
    }
    void Move() { ++now.moves; }
    void Came(std::uint64_t guid)
    {
        Member& mate = members[guid];
        mate.heldEnds = now.stopEnds;
        mate.heldWaits = now.waits;
        mate.heldMoves = std::max(mate.heldMoves, now.moves);
    }

    OldRows Take(std::uint64_t guid)
    {
        OldRows took;
        Member& state = members[guid];
        if (state.asked.waits > state.heldWaits)
        {
            if (!state.askedAway)
            {
                took.wait = std::max<std::uint32_t>(state.asked.lastWaitCount, 1);
                took.waitNode = state.asked.lastWaitNode;
            }
            state.heldWaits = state.asked.waits;
        }
        if (state.asked.moves > state.heldMoves)
        {
            took.moved = !state.askedAway;
            state.heldMoves = state.asked.moves;
        }
        if (state.asked.stopEnds > state.heldEnds)
        {
            if (!state.askedAway)
            {
                took.stopOverNode = state.asked.lastEndNode;
                took.stopOverCode = state.asked.lastEndCode;
            }
            state.heldEnds = state.asked.stopEnds;
        }
        return took;
    }
};

void EventTable()
{
    using Stops = std::vector<std::pair<std::uint32_t, StopEnd>>;
    GroupEvents events;
    events.StopOver(11, StopEnd::Done, {});
    events.StopOver(12, StopEnd::Failed, {2});
    Check(events.Rows(1, 0, 2).stopsOver == Stops{{11, StopEnd::Done}, {12, StopEnd::Failed}},
          "events: two stops over between two takes give two rows, the older first");
    Check(events.Rows(1, 0, 1).stopsOver == Stops{{11, StopEnd::Done}},
          "events: a take writes what was published as its job asked, a later end at the next take");
    Check(events.Rows(1, 1, 2).stopsOver == Stops{{12, StopEnd::Failed}}, "events: and that one once");
    Check(events.Rows(2, 0, 2).stopsOver == Stops{{11, StopEnd::Done}}, "events: a member away at an end writes none");
    events.Came(3);
    Check(events.Rows(3, 0, 2).stopsOver.empty(), "events: a stop over before a member came is not its row");

    events.Wait(13, 1, {2});
    events.StopOver(13, StopEnd::Waited, {2});
    events.Move();
    EventRows const present = events.Rows(1, 2, events.Last());
    EventRows const away = events.Rows(2, 2, events.Last());
    Check(present.wait == 1 && present.waitNode == 13 && present.moved && present.stopsOver.size() == 1,
          "events: a present member writes the wait, its stop over and the move");
    Check(!away.wait && !away.moved && away.stopsOver.empty(), "events: the member waited for writes none of them");
    events.Move();
    Check(events.Rows(2, 5, events.Last()).moved, "events: only the move after that wait");

    for (int i = 0; i < 1000; ++i)
        events.StopOver(100 + i, StopEnd::Done, {});
    EventRows const late = events.Rows(1, 0, events.Last());
    Check(events.Size() == GroupEvents::KEPT && late.wait == 1 && late.moved &&
              late.stopsOver.back() == std::pair{1099u, StopEnd::Done},
          "events: the list keeps its size, and the newest of each kind");
}

void EventSearch()
{
    std::mt19937 random(SEED);
    auto const pick = [&random](int from, int to) { return std::uniform_int_distribution<int>(from, to)(random); };
    std::string first;
    int same = 0;
    int lost = 0;
    int waits = 0;
    int moves = 0;
    int stale = 0;
    int joins = 0;
    for (int run = 0; run < SEARCHES && first.empty(); ++run)
    {
        // A member as both sides see it: the event numbers its job asked with and it wrote up to
        struct Mate
        {
            bool in{false};
            bool wrote{false};
            bool away{false};
            bool asked{false};
            bool askedAway{false};
            std::uint32_t askedTo{0};
            std::uint32_t held{0};
        };
        // The ends as they happened, with who was there for them, kept apart from both sides
        struct End
        {
            std::uint32_t sequence{0};
            std::uint32_t node{0};
            StopEnd why{StopEnd::None};
            std::vector<std::uint64_t> there;
        };
        std::map<std::uint64_t, Mate> mates;
        std::vector<End> ends;
        OldCounters old;
        GroupEvents events;
        OldCounters::Copies published;
        std::uint32_t publishedTo = 0;
        std::uint32_t publishedAway = 0;
        bool plan = false;
        for (std::uint64_t guid = 1; guid <= 4; ++guid)
            mates[guid].in = guid <= 2;
        std::string said;
        for (int step = 0; step < 40 && first.empty(); ++step)
        {
            std::vector<std::uint64_t> away;
            std::vector<std::uint64_t> there;
            for (auto const& [guid, mate] : mates)
                if (mate.in && mate.away)
                    away.push_back(guid);
                else if (mate.in && mate.wrote)
                    there.push_back(guid);
            std::uint64_t const guid = pick(1, 4);
            Mate& mate = mates[guid];
            int const what = pick(0, 11);
            std::uint32_t const node = pick(1, 900);
            said += " " + std::to_string(what) + ":" + std::to_string(guid);
            if (what <= 2)
            {
                StopEnd const why = static_cast<StopEnd>(pick(1, 4));
                old.StopOver(node, why, away);
                events.StopOver(node, why, away);
                ends.push_back({events.Last(), node, why, there});
            }
            else if (what == 3)
            {
                std::uint32_t const count = pick(1, 3);
                old.Wait(node, count, away);
                events.Wait(node, count, away);
            }
            else if (what == 4)
            {
                old.Move();
                events.Move();
            }
            else if (what == 5)
                mate.away = mate.in && !mate.away;
            else if (what == 6)
            {
                // Joins or leaves: the plan goes; the group keeps its counts and its list, the others their cursors
                plan = false;
                if (mate.in)
                {
                    old.members.erase(guid);
                    events.Gone(guid);
                    for (End& end : ends)
                        std::erase(end.there, guid);
                    mate = {};
                }
                else
                    mate.in = true;
            }
            else if (what <= 8)
            {
                plan = true;
                published = old.now;
                publishedTo = events.Last();
                publishedAway = 0;
                for (auto const& [one, other] : mates)
                    publishedAway |= other.away ? 1u << one : 0;
            }
            else if (what <= 10 && mate.in)
            {
                // Its goals job asks: the first write, then the published plan's counts
                if (!mate.wrote)
                {
                    old.Came(guid);
                    events.Came(guid);
                    joins += events.Last() ? 1 : 0;
                    mate.wrote = true;
                }
                mate.asked = plan;
                if (!plan)
                    continue;
                mate.askedAway = (publishedAway >> guid) & 1;
                mate.askedTo = publishedTo;
                old.members[guid].asked = published;
                old.members[guid].askedAway = mate.askedAway;
            }
            else if (what == 11 && mate.asked)
            {
                OldRows const was = old.Take(guid);
                EventRows const rows = mate.askedAway ? EventRows{} : events.Rows(guid, mate.held, mate.askedTo);
                std::vector<std::pair<std::uint32_t, StopEnd>> seen;
                for (End const& end : ends)
                    if (!mate.askedAway && end.sequence > mate.held && end.sequence <= mate.askedTo &&
                        std::find(end.there.begin(), end.there.end(), guid) != end.there.end())
                        seen.emplace_back(end.node, end.why);
                mate.held = std::max(mate.held, mate.askedTo);
                mate.asked = false;

                bool ok = rows.wait == was.wait && rows.waitNode == was.waitNode && rows.moved == was.moved;
                ok = ok && rows.stopsOver == seen;
                // The old row is the newest of the new ones; what it had no row for is what it lost
                if (was.stopOverCode)
                    ok = ok && !rows.stopsOver.empty() &&
                         rows.stopsOver.back() == std::pair{was.stopOverNode, static_cast<StopEnd>(was.stopOverCode)};
                same += was.stopOverCode ? 1 : 0;
                lost += static_cast<int>(rows.stopsOver.size()) - (was.stopOverCode ? 1 : 0);
                waits += was.wait ? 1 : 0;
                moves += was.moved ? 1 : 0;
                stale += mate.held < events.Last() ? 1 : 0;
                if (!ok)
                    first = "run " + std::to_string(run) + ":" + said;
            }
        }
    }
    Check(first.empty(),
          "events (invariant): each take writes the old counters' rows, and each stop over it lost: " + first);
    Check(same > 1000 && lost > 1000 && waits > 500 && moves > 500 && stale > 1000 && joins > 1000,
          "events: the generator reached rows of each kind, rows the counters lost, late takes and joins");
    std::printf("events: %d stop rows as before, %d the counters lost, %d waits, %d moves\n", same, lost, waits, moves);
}

// Groups-3 GC21: a plan asked for by someone else than a member (PlanTurn)
void PlanTurnTable()
{
    PlanTurn turn;
    Check(!turn.Due(true) && !turn.inFlight, "plan turn: nothing wanted, nothing due");
    turn.Want();
    Check(turn.Due(true) && !turn.Due(false), "plan turn: due once wanted, nothing out and all written");
    turn.Launch(7);
    Check(!turn.wanted && turn.inFlight == 7 && !turn.Due(true), "plan turn: a launch clears the want");
    turn.Want();
    Check(!turn.Due(true), "plan turn: never due with a job out");
    turn.Answer(6);
    Check(turn.inFlight == 7, "plan turn: another job's answer leaves the flag");
    turn.Answer(7);
    Check(!turn.inFlight && turn.Due(true), "plan turn: a want made while a job was out is due at its answer");
}

// Groups-3 GC22: PlanTurn in the board's own order of things (Write, ShareWaiting, AskPrice, Publish, Forget), over
// random orders of writes, roster changes, absences, price asks and answers (published, dropped, empty). Invariants:
// 1. never two jobs out for a group; 2. once every member has written (or is away) and no job is out, the group has a
// plan, or its last job for this roster answered empty, or a member is asked; 3. an empty answer alone asks nobody;
// 4. left alone it comes to rest: its members' asks launch a job each and stop
struct TurnModel
{
    struct Mate
    {
        bool written = false;
        bool away = false;
        bool asked = false;  // ShareWaiting asked it: its write comes
    };
    struct Job
    {
        std::uint64_t id = 0;
        std::uint64_t token = 0;
        std::uint64_t seq = 0;
    };
    PlanTurn turn;
    std::vector<int> group;   // the group's roster now
    std::vector<int> roster;  // the entry's, as its last write had it
    std::map<int, Mate> mates;
    std::vector<Job> out;  // the workers' jobs, those of an entry forgotten too
    std::uint64_t ids = 0;
    std::uint64_t token = 0;
    std::uint64_t seq = 0;
    std::optional<std::uint64_t> plan;  // the published plan's inputSeq
    bool empty = false;                 // the last answer for this roster gave no plan
    bool two = false;

    bool Complete() const
    {
        return token && std::all_of(roster.begin(), roster.end(),
                                    [this](int id)
                                    {
                                        auto const it = mates.find(id);
                                        return it != mates.end() && (it->second.written || it->second.away);
                                    });
    }
    // The entry's own job is out at a worker
    bool Out() const
    {
        return std::any_of(out.begin(), out.end(), [this](Job const& job) { return job.id == turn.inFlight; });
    }
    void Write(int member, std::vector<int> const& away)
    {
        if (!token || roster != group)
        {
            std::erase_if(mates, [this](auto const& mate)
                          { return std::find(group.begin(), group.end(), mate.first) == group.end(); });
            for (auto& [id, mate] : mates)
                mate.away = false;
            token = ++ids;
            roster = group;
            plan.reset();
            empty = false;
            ++seq;
            turn.wanted = false;
        }
        for (int id : roster)
        {
            bool const gone = std::find(away.begin(), away.end(), id) != away.end();
            if (mates[id].away != gone)
                ++seq;
            mates[id].away = gone;
        }
        mates[member].asked = false;
        mates[member].written = true;
        if (!Complete() || turn.inFlight || (plan && *plan >= seq))
            return;
        two = two || Out();
        Job const job{++ids, token, seq};
        turn.Launch(job.id);
        out.push_back(job);
    }
    // A member's planner tick; true: it is asked for a write now
    bool Tick(int member)
    {
        auto const it = mates.find(member);
        if (it == mates.end() || it->second.asked || !turn.Due(Complete()))
            return false;
        it->second.asked = true;
        return true;
    }
    void AskPrice()
    {
        if (!token || std::none_of(mates.begin(), mates.end(), [](auto const& mate) { return !mate.second.away; }))
            return;
        ++seq;
        turn.Want();
    }
    void Answer(std::size_t at, bool built)
    {
        Job const job = out[at];
        out.erase(out.begin() + static_cast<std::ptrdiff_t>(at));
        if (!token)
            return;
        bool const dropped = job.token != token;
        turn.Answer(job.id, dropped);
        if (dropped)
            return;
        empty = !built;
        if (built)
            plan = job.seq;
    }
    void Forget()
    {
        turn = {};
        roster.clear();
        mates.clear();
        token = seq = 0;
        plan.reset();
        empty = false;
    }
    bool AnyAsked() const
    {
        return std::any_of(mates.begin(), mates.end(), [](auto const& mate) { return mate.second.asked; });
    }
};

void PlanTurnSearch()
{
    std::mt19937 random(20261224);
    auto const pick = [&random](int low, int high) { return std::uniform_int_distribution<int>(low, high)(random); };
    std::string first;
    std::size_t drops = 0;
    std::size_t orphans = 0;
    std::size_t empties = 0;
    std::size_t prices = 0;
    std::size_t rests = 0;
    for (int run = 0; run < 20000 && first.empty(); ++run)
    {
        TurnModel board;
        board.group = {0, 1};
        std::string trace;
        auto const fail = [&](char const* what)
        {
            if (first.empty())
                first = "run " + std::to_string(run) + ", " + what + ":" + trace;
        };
        auto const awayNow = [&]()
        {
            std::vector<int> away;
            for (int id : board.group)
                if (pick(0, 5) == 0)
                    away.push_back(id);
            return away;
        };
        int const steps = pick(3, 25);
        for (int i = 0; i < steps && first.empty(); ++i)
        {
            int const member = board.group[static_cast<std::size_t>(pick(0, static_cast<int>(board.group.size()) - 1))];
            switch (pick(0, 9))
            {
                case 0:
                case 1:
                case 2:
                    trace += " write" + std::to_string(member);
                    board.Write(member, awayNow());
                    break;
                case 3:
                    trace += " tick" + std::to_string(member);
                    board.Tick(member);
                    break;
                case 4:
                case 5:
                {
                    int const other = pick(0, 4);
                    auto const at = std::find(board.group.begin(), board.group.end(), other);
                    if (at == board.group.end())
                        board.group.push_back(other);
                    else if (board.group.size() > 2)
                        board.group.erase(at);
                    std::sort(board.group.begin(), board.group.end());
                    trace += " roster" + std::to_string(other);
                    break;
                }
                case 6:
                    trace += " price";
                    ++prices;
                    board.AskPrice();
                    break;
                case 7:
                    if (pick(0, 3) == 0)
                    {
                        trace += " forget";
                        board.Forget();
                    }
                    break;
                default:
                    if (!board.out.empty())
                    {
                        std::size_t const at =
                            static_cast<std::size_t>(pick(0, static_cast<int>(board.out.size()) - 1));
                        bool const built = pick(0, 2) != 0;
                        bool const present = board.token && board.out[at].token == board.token;
                        bool const wanted = board.turn.wanted;
                        orphans += board.token && board.out[at].id != board.turn.inFlight ? 1 : 0;
                        drops += board.token && !present && board.out[at].id == board.turn.inFlight ? 1 : 0;
                        trace += present ? (built ? " plan" : " empty") : " dropped";
                        board.Answer(at, built);
                        if (present && !built)
                        {
                            ++empties;
                            if (board.turn.wanted != wanted)
                                fail("an empty answer asked");
                        }
                    }
                    break;
            }
            if (board.two)
                fail("two jobs out");
            // The entry's roster is the group's: a change its members have not written yet is their write's
            if (board.token && board.roster == board.group && board.Complete() && !board.turn.inFlight && !board.plan &&
                !board.empty && !board.AnyAsked() && !board.turn.Due(true))
                fail("no plan, no job, nobody asked");
        }
        // Left alone: the members tick, those asked write, the answers come
        if (!board.token || board.roster != board.group || !first.empty())
            continue;
        ++rests;
        std::vector<int> away;
        for (int id : board.roster)
            if (board.mates[id].away)
                away.push_back(id);
        bool still = false;
        for (int round = 0; round < 6 && !still; ++round)
        {
            still = board.out.empty();
            while (!board.out.empty())
                board.Answer(0, true);
            for (int id : board.roster)
                still = !board.Tick(id) && still;
            for (int id : board.roster)
                if (board.mates[id].asked)
                {
                    still = false;
                    board.Write(id, away);
                }
        }
        if (!still)
            fail("no rest: a member is asked again and again");
        else if (board.Complete() && !board.plan && !board.empty)
            fail("at rest without a plan");
    }
    std::printf("info: plan turn search: %zu dropped, %zu of a gone entry, %zu empty, %zu price asks, %zu rests\n",
                drops, orphans, empties, prices, rests);
    Check(first.empty() && drops > 0 && orphans > 0 && empties > 0 && prices > 0 && rests > 0,
          "plan turn search (GC22): one job at a time, and a written group has a plan, an empty answer or an asked "
          "member" +
              (first.empty() ? std::string() : "; first: " + first));
}

int main()
{
    Table();
    FitTable();
    Search();
    HeldStop();
    CompanyRule();
    KeyStable();
    KeySearch();
    HoldSearch();
    PartyTable();
    SpotAims();
    PartySteps();
    PartyWalk();
    RestHoldTable();
    SightLooks();
    AwayByMap();
    PlanBoundTable();
    KillLeaveWait();
    ApartTable();
    EventTable();
    EventSearch();
    PlanTurnTable();
    PlanTurnSearch();
    std::printf("quest-group-rules: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
