/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "WalkCompare.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <string_view>

#include "BotTravel.h"
#include "HeldTrip.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Timer.h"
#include "WorldLog.h"

namespace WalkCompare
{
namespace
{
using BotMotionRules::Place;
using WalkRules::Result;
using WalkRules::Who;

using WalkWatch::UNKNOWN_YARDS;
constexpr float NOT_MEASURED = -1.0f;
// The two clocks look at different ticks: give-ups this near to each other agree
constexpr std::uint32_t AGREE_MS = 2000;
constexpr float GREW_YARDS = 140.0f;  // 30 s of a run
constexpr float ROUND_RATIO = 1.5f;   // a longer way than this over the straight line leads round
constexpr char const* GOING = "going";
constexpr char const* STALLED = "stalled";

constexpr std::array<char const*, 3> SITE_WORDS = {"quest", "gather", "loot"};

float Yards(Place const& a, Place const& b) { return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z); }

float Shown(float yards) { return yards == UNKNOWN_YARDS ? NOT_MEASURED : yards; }

WalkRules::Kind KindOf(Site site) { return site == Site::Loot ? WalkRules::Kind::Loot : WalkRules::Kind::Walk; }

char const* WordOf(Twin const& twin)
{
    switch (twin.watch.record.result)
    {
        case Result::Arrived:
            return "arrived";
        case Result::Stalled:
            return STALLED;
        case Result::Blocked:
            return "blocked";
        case Result::NoWay:
            return "no_way";
        default:
            return twin.watch.who == Who::Walk ? GOING : "held";
    }
}

float RestStraight(PlayerbotAI*, Player const&, Place const& end, Place const& goal) { return Yards(end, goal); }

float RestOnRoute(PlayerbotAI* botAI, Player const& bot, Place const& end, Place const& goal)
{
    return WalkWatch::RestOnTrip(botAI, bot, end, goal, true);
}

void Row(Twin& twin, Player* bot, char const* oldWord)
{
    twin.rowed = true;
    std::string const words = std::string(oldWord) + ">" + WordOf(twin);
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::WalkCompare, SITE_WORDS[static_cast<std::size_t>(twin.site)],
                       words, Shown(twin.watch.left),
                       {{"straight", twin.straight},
                        {"way", twin.way},
                        {"clock_s", twin.watch.record.clockMs / 1000.0f},
                        {"held_s", twin.heldMs / 1000.0f},
                        {"range", twin.range}},
                       twin.ref);
}

// The two counts: a loot walk's way against its straight line, and a walk whose own way grew
void Count(Twin& twin, Player* bot, float least)
{
    if (twin.site == Site::Loot && !twin.wayRowed)
    {
        twin.wayRowed = true;
        float const ratio = twin.straight > 0.0f ? twin.way / twin.straight : 1.0f;
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::WalkCompare, "loot_way",
                           ratio > ROUND_RATIO ? "round" : "direct", twin.way,
                           {{"straight", twin.straight}, {"ratio", ratio}}, twin.ref);
    }
    float const left = twin.watch.left;
    if (!twin.watch.raised && !twin.grewRowed && least != UNKNOWN_YARDS && left - least > GREW_YARDS)
    {
        twin.grewRowed = true;
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::WalkCompare, "grew",
                           SITE_WORDS[static_cast<std::size_t>(twin.site)], left - least,
                           {{"straight", twin.straight}, {"way", twin.way}, {"least", least}}, twin.ref);
    }
}
}  // namespace

void Look(Twin& twin, PlayerbotAI* botAI, Walk const& walk)
{
    if (!WorldLog::Active())
        return;
    Player* const bot = botAI->GetBot();
    std::uint32_t const nowMs = getMSTime();
    Place const at{bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    if (walk.fresh || !twin.watch.begun || !WalkRules::SameGoal(twin.watch.record.goal, walk.goal))
    {
        twin = Twin{};
        twin.site = walk.site;
        twin.ref = walk.ref;
        twin.watch.lookMs = nowMs;
        twin.countAt = at;
    }

    HeldTrip const* const trip = walk.site == Site::Loot ? nullptr : botAI->GetTravel().Trip();
    WalkWatch::Walk seen;
    seen.kind = KindOf(walk.site);
    seen.goal = walk.goal;
    // A quest's or a gathering's walk is the trip's while one is held
    seen.who = trip ? WalkWatch::WhoOnTrip(botAI, *trip) : WalkWatch::WhoHas(botAI, nowMs);
    seen.rest = trip ? RestOnRoute : RestStraight;
    seen.gaps = walk.site == Site::Loot;
    std::uint32_t const span = nowMs - twin.watch.lookMs;
    float const least = twin.watch.record.least;
    WalkWatch::Look(twin.watch, botAI, seen);
    twin.straight = Yards(at, walk.goal.place);
    if (twin.watch.firstReading)
    {
        twin.way = twin.watch.left;
        Count(twin, bot, least);
    }

    if (twin.watch.record.least < least)
    {
        twin.countAt = at;
        twin.range = 0.0f;
        twin.heldMs = 0;
    }
    twin.range = std::max(twin.range, Yards(twin.countAt, at));
    if (twin.watch.apart || twin.watch.who != Who::Walk)
        twin.heldMs += span;

    if (twin.watch.record.result == Result::UnderWay || twin.rowed)
        return;
    if (!twin.gaveMs)
        twin.gaveMs = std::max<std::uint32_t>(nowMs, 1);
    else if (nowMs - twin.gaveMs >= AGREE_MS)
        Row(twin, bot, GOING);
}

void Look(std::shared_ptr<Twin>& twin, PlayerbotAI* botAI, Walk const& walk)
{
    if (!WorldLog::Active())
        return;
    if (!twin)
        twin = std::make_shared<Twin>();
    Look(*twin, botAI, walk);
}

void GaveUp(Twin& twin, PlayerbotAI* botAI, char const* word)
{
    if (WorldLog::Active() && twin.watch.begun && !twin.rowed && std::string_view(word) != WordOf(twin))
    {
        bool const agrees = twin.watch.record.result == Result::UnderWay && std::string_view(word) == STALLED &&
                            twin.watch.record.clockMs + AGREE_MS >= WalkRules::LimitMs(twin.watch.record.kind);
        if (!agrees)
            Row(twin, botAI->GetBot(), word);
    }
    twin = Twin{};
}

void GaveUp(std::shared_ptr<Twin> const& twin, PlayerbotAI* botAI, char const* word)
{
    if (twin)
        GaveUp(*twin, botAI, word);
}
}  // namespace WalkCompare
