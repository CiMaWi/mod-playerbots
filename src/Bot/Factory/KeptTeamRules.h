/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_KEPTTEAMRULES_H
#define _PLAYERBOT_KEPTTEAMRULES_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <optional>
#include <vector>

// Which ladder teams of one size stay online whole. Pure: tests/kept-team-selftest.cpp runs the same code
namespace KeptTeamRules
{
struct Team
{
    std::uint32_t Id = 0;
    std::uint32_t Rating = 0;
    std::uint8_t Size = 0;
    std::uint8_t Online = 0;      // members online
    bool Free = false;            // no match, move or busy member: it could answer a player, or could once online
    std::uint32_t KeptUntil = 0;  // 0: not kept
    std::uint32_t Tie = 0;        // random, for equal teams
    bool Brought = false;         // kept because it logged in for a player's queue

    bool IsWhole() const { return Free && Online >= Size; }
    bool IsHeld(std::uint32_t now) const { return KeptUntil > now; }
};

// Whether a serves better than b: one kept already, then the one that needs the fewest logins, one whose time is up
// last
inline bool Before(Team const& a, Team const& b, std::uint32_t now)
{
    if (a.IsHeld(now) != b.IsHeld(now))
        return a.IsHeld(now);

    if ((a.KeptUntil == 0) != (b.KeptUntil == 0))
        return a.KeptUntil == 0;

    int const missingA = a.Size - std::min(a.Online, a.Size);
    int const missingB = b.Size - std::min(b.Online, b.Size);
    if (missingA != missingB)
        return missingA < missingB;

    return a.Tie < b.Tie;
}

// The indexes of the teams to keep: `wanted` free ones, one from each equal part of the rating order and the rest from
// anywhere; with them the kept ones that came for a player until their time is up, and up to as many again that play or
// still stand in for a chosen team that is not whole yet
inline std::vector<std::size_t> Choose(std::vector<Team> const& teams, std::uint32_t wanted, std::uint32_t now)
{
    std::vector<std::size_t> order(teams.size());
    std::iota(order.begin(), order.end(), std::size_t(0));
    std::sort(
        order.begin(), order.end(), [&teams](std::size_t a, std::size_t b)
        { return teams[a].Rating != teams[b].Rating ? teams[a].Rating < teams[b].Rating : teams[a].Id < teams[b].Id; });

    std::vector<bool> taken(teams.size(), false);
    std::vector<std::size_t> chosen;
    auto const take = [&](std::size_t from, std::size_t to)
    {
        std::size_t best = teams.size();
        for (std::size_t i = from; i < to; ++i)
        {
            std::size_t const index = order[i];
            if (teams[index].Free && !taken[index] && (best == teams.size() || Before(teams[index], teams[best], now)))
                best = index;
        }

        if (best == teams.size())
            return false;

        taken[best] = true;
        chosen.push_back(best);
        return true;
    };

    for (std::size_t part = 0; part < wanted; ++part)
        take(part * order.size() / wanted, (part + 1) * order.size() / wanted);

    while (chosen.size() < wanted && take(0, order.size()))
    {
    }

    std::size_t notWhole = 0;
    for (std::size_t const index : chosen)
        notWhole += !teams[index].IsWhole();

    std::size_t more = wanted;
    for (std::size_t const index : order)
    {
        Team const& team = teams[index];
        if (taken[index] || !team.KeptUntil)
            continue;

        if (team.Brought && team.IsHeld(now))
        {
            chosen.push_back(index);
            continue;
        }

        bool const standsIn = notWhole && team.IsWhole();
        if (!more || (!standsIn && (team.Free || !team.IsHeld(now))))
            continue;

        --more;
        notWhole -= standsIn;
        chosen.push_back(index);
    }

    return chosen;
}

// Of the chosen teams those that fit into `mostBots`, with `otherBots` kept beside this size: kept ones always, new
// ones while there is room. A team whose time is up takes none, so the next one may log in while it stands in
inline std::vector<std::size_t> Within(std::vector<Team> const& teams, std::vector<std::size_t> const& chosen,
                                       std::size_t otherBots, std::size_t mostBots, std::uint32_t now)
{
    std::size_t bots = otherBots;
    for (Team const& team : teams)
        bots += team.IsHeld(now) ? team.Size : 0;

    std::vector<std::size_t> fitting;
    for (std::size_t const index : chosen)
    {
        Team const& team = teams[index];
        if (!team.KeptUntil)
        {
            if (bots + team.Size > mostBots)
                continue;

            bots += team.Size;
        }

        fitting.push_back(index);
    }

    return fitting;
}

inline std::uint32_t Distance(Team const& team, std::uint32_t rating)
{
    return std::max(team.Rating, rating) - std::min(team.Rating, rating);
}

// The free team nearest to a rating (without one: any) that still has members offline, without the ones in `avoid`; the
// size of `teams`: none
inline std::size_t NearestOffline(std::vector<Team> const& teams, std::optional<std::uint32_t> rating,
                                  std::vector<std::uint32_t> const& avoid)
{
    auto const distance = [rating](Team const& team) { return rating ? Distance(team, *rating) : team.Tie; };
    std::size_t best = teams.size();
    for (std::size_t i = 0; i < teams.size(); ++i)
    {
        Team const& team = teams[i];
        if (!team.Free || team.IsWhole() || std::find(avoid.begin(), avoid.end(), team.Id) != avoid.end())
            continue;

        if (best == teams.size() || distance(team) < distance(teams[best]))
            best = i;
    }

    return best;
}
}  // namespace KeptTeamRules

#endif
