/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GOALMEETHARNESS_H
#define _PLAYERBOT_GOALMEETHARNESS_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "GoalModelHarness.h"

// The goal model's guild meeting (guilds WGU3b, plan 3.5), run by goal-model-selftest: a header of its own as
// GoalOfferHarness.h is. What always holds: without a meeting to decide on the plan is the same as without a guild, and
// a bot that is sick or has a purpose never gets the option
namespace Planner
{
namespace GoalHarness
{
constexpr std::uint32_t MEETING_GUILD = 31;
constexpr std::uint32_t MEETING_START = 1790000000;

// The meeting `untilStart` seconds before its start, seen by a member so many minutes on foot away
inline GuildMeeting MeetingIn(std::int32_t untilStart, float walkMinutes)
{
    GuildMeeting meeting;
    meeting.guild = MEETING_GUILD;
    meeting.start = MEETING_START;
    meeting.end = MEETING_START + GuildRules::MEETING_WAIT + GuildRules::MEETING_LASTS;
    meeting.now = static_cast<std::uint32_t>(static_cast<std::int64_t>(MEETING_START) - untilStart);
    meeting.place = {EASTERN, -9465.0f, 440.0f, 0.0f};
    meeting.walkMinutes = walkMinutes;
    return meeting;
}

inline std::string MeetingWord(Ranked const& ranked)
{
    return ranked.meetingAnswer ? ranked.meetingAnswer->word : std::string("no answer");
}

inline std::vector<Check> MeetChecks()
{
    std::vector<Check> checks;
    Snapshot const bot = Bot(10, FLUSH);
    RoutePlan const route = SampleRoute(bot);
    Situation quests = Base();
    quests.spots = {Spot(30, 40.0f, 5.0f)};
    quests.route = &route;
    Ranked const plain = Rank(bot, quests);
    auto const with = [&quests](GuildMeeting const& meeting)
    {
        Situation situation = quests;
        situation.meeting = meeting;
        return situation;
    };

    // Ten minutes before the start, four minutes away: it comes, before its quests, until the wait is over
    Situation const near = with(MeetingIn(600, 4.0f));
    Ranked const comes = Rank(bot, near);
    Option const* const top = Top(comes);
    Add(checks, "guild meeting: a member goes there before its quest work, its minutes the time until the wait ends",
        TopIs(comes, GoalKind::GuildMeet, MEETING_GUILD, GUILD_MEETING_REASON) && MeetingWord(comes) == "comes" &&
            comes.meetingAnswer->guild == MEETING_GUILD && comes.meetingAnswer->start == MEETING_START &&
            std::abs(top->minutes - 25.0f) < 0.01f && top->valuePerMinute > 0.0f && top->place.y == 440.0f &&
            std::any_of(comes.options.begin(), comes.options.end(), IsRoute),
        Summary(comes));

    // Each decline by its word, in the order of the gates: each case adds the gate before the last one's
    Snapshot member = bot;
    Situation situation = with(MeetingIn(600, 4.0f));
    std::string wrong;
    auto const declines = [&](std::string const& word)
    {
        Ranked const ranked = Rank(member, situation);
        if (Has(ranked, GoalKind::GuildMeet) || MeetingWord(ranked) != word)
            wrong += word + " (" + MeetingWord(ranked) + ") ";
    };
    member.traits = TraitRules::BotTraits{};
    member.traits->Values[TraitRules::Index(TraitRules::Trait::Sociability)] = -TraitRules::MAX_VALUE;
    member.traits->Values[TraitRules::Index(TraitRules::Trait::Loyalty)] = -TraitRules::MAX_VALUE;
    declines("not_inclined");
    situation.meeting.walkMinutes = 16.0f;
    declines("too_far");
    situation.meeting.walkMinutes.reset();
    declines("too_far");
    situation.meeting.instance = true;
    declines("instance");
    member.groupSize = 2;
    declines("grouped");
    for (std::uint8_t const kind : {std::uint8_t{0}, PURPOSE_KIND_QUESTING, PURPOSE_KIND_ELITE, PURPOSE_KIND_COMPANY})
    {
        member.purpose = true;
        member.purposeKind = kind;
        declines("purpose");
    }
    member.sickMs = 60000;
    declines("sick");
    member.sickErrandOpen = true;
    declines("sick");
    situation.dead = true;
    declines("dead");
    Add(checks, "guild meeting: each gate declines by its own word, the first that holds names it", wrong.empty(),
        wrong);

    // Under the questing test it is no quest work: the option is dropped and the answer says so
    Situation questing = near;
    questing.questingOnly = true;
    Ranked const kept = Rank(bot, questing);
    Add(checks, "guild meeting: a test's questing_only drops it, the answer names it",
        !Has(kept, GoalKind::GuildMeet) && MeetingWord(kept) == QUESTING_ONLY_REASON, Summary(kept));

    // The time to set out is by the way; who is on the way or there stays to the end of the wait
    GuildMeeting const early = MeetingIn(1200, 4.0f);
    GuildMeeting under = early;
    under.setOut = true;
    GuildMeeting const waits = MeetingIn(-899, 0.0f);
    GuildMeeting const late = MeetingIn(-600, 5.0f);
    Add(checks, "guild meeting: not before its time to set out, but on the way it goes on; too late for the wait",
        MeetingWord(Rank(bot, with(early))) == "no answer" && Has(Rank(bot, with(under)), GoalKind::GuildMeet) &&
            Has(Rank(bot, with(waits)), GoalKind::GuildMeet) && MeetingWord(Rank(bot, with(late))) == "too_late",
        MeetingWord(Rank(bot, with(early))) + " / " + MeetingWord(Rank(bot, with(late))));

    // Without a meeting to decide on the plan is the same, for a bot with every kind of thing to do and without
    GuildMeeting noGuild = MeetingIn(600, 4.0f);
    noGuild.guild = 0;
    GuildMeeting none;
    none.guild = MEETING_GUILD;
    none.now = MEETING_START;
    GuildMeeting const ended = MeetingIn(-static_cast<std::int32_t>(GuildRules::HOUR) * 3, 4.0f);
    GuildMeeting const waitOver = MeetingIn(-900, 0.0f);
    Situation bare = Base();
    Situation poor = quests;
    poor.shortfallCopper = 5000;
    bool same = true;
    for (Situation const& base : {quests, bare, poor})
        for (std::uint32_t sickMs : {0u, 60000u})
        {
            Snapshot someone = bot;
            someone.sickMs = sickMs;
            Ranked const before = Rank(someone, base);
            for (GuildMeeting const& meeting : {noGuild, none, ended, waitOver, early})
            {
                Situation after = base;
                after.meeting = meeting;
                Ranked const ranked = Rank(someone, after);
                same = same && SameRanked(before, ranked) && !ranked.meetingAnswer;
            }
        }
    Add(checks, "guild meeting: without a meeting to decide on, the plan is as before", same, Summary(plain));

    // A declined meeting changes no rank either
    Snapshot grouped = bot;
    grouped.groupSize = 2;
    Add(checks, "guild meeting: declined, the ranking is as before",
        SameOptions(Rank(grouped, quests), Rank(grouped, near)), Summary(Rank(grouped, near)));

    // Random members and meetings: sick or with a purpose never, and offered only while the bot can still wait there
    std::uint64_t random = 0x3B;
    auto const draw = [&random](std::uint32_t below)
    { return static_cast<std::uint32_t>(TraitRules::NextRandom(random) % below); };
    std::uint32_t offered = 0;
    bool sound = true;
    for (std::uint32_t i = 0; i < 4000; ++i)
    {
        Snapshot someone = bot;
        someone.traits = TraitRules::Roll(i + 1, 1, HUMAN, WARRIOR);
        someone.sickMs = draw(4) ? 0 : 60000;
        someone.sickErrandOpen = draw(2);
        someone.purpose = draw(4) == 0;
        someone.purposeKind = static_cast<std::uint8_t>(draw(5));
        someone.groupSize = draw(5) ? 0 : 3;
        Situation some =
            with(MeetingIn(static_cast<std::int32_t>(draw(6000)) - 3000, static_cast<float>(draw(200)) / 10.0f));
        some.dead = draw(8) == 0;
        some.meeting.setOut = draw(2);
        Ranked const ranked = Rank(someone, some);
        Option const* const option = Find(ranked, GoalKind::GuildMeet, MEETING_GUILD);
        if (!option)
        {
            sound = sound && MeetingWord(ranked) != "comes";
            continue;
        }
        ++offered;
        sound = sound && !someone.sickMs && !someone.purpose && !someone.groupSize && !some.dead &&
                MeetingWord(ranked) == "comes" && *some.meeting.walkMinutes < option->minutes;
    }
    Add(checks, "guild meeting: never for a sick, dead or grouped bot or one with a purpose, always in time",
        sound && offered > 100, std::to_string(offered) + " of 4000 offered");

    // Its place among the kinds
    auto const placeOf = [](GoalKind kind, NeedLevel level, bool forced)
    {
        Option option;
        option.kind = kind;
        option.level = level;
        option.forced = forced;
        return KindPlaceOf(option);
    };
    KindPlace const meet = placeOf(GoalKind::GuildMeet, NeedLevel{}, false);
    Add(checks, "guild meeting: after a forced goal, a pressing need and an offer's Join, before any other need",
        placeOf(GoalKind::SickWait, NeedLevel{}, true) < meet &&
            placeOf(GoalKind::Errand, NeedLevel::Pressing, false) < meet &&
            placeOf(GoalKind::Join, NeedLevel{}, false) < meet && meet < placeOf(GoalKind::Errand, NeedLevel{}, false),
        "");
    return checks;
}
}  // namespace GoalHarness
}  // namespace Planner

#endif
