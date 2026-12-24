/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_MAPSIDE_H
#define PLAYERBOTS_MAPSIDE_H

#include <array>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include "SharedDefines.h"
#include "SideTasks.h"

class Battlefield;
class Battleground;
class Player;

// The match a side plan is for: a battleground, or a war in the open world. World thread only.
class SideMatch
{
public:
    virtual ~SideMatch() = default;

    virtual uint32 Id() const = 0;
    virtual std::vector<Player*> Players() const = 0;
    virtual std::optional<BgSide::Point> GraveyardOf(Player* dead) const = 0;
    // Milliseconds since the last wave stood up
    virtual uint32 SinceLastWaveMs() const = 0;
    virtual Battleground* Bg() const { return nullptr; }
};

// What the side plan needs of one map: its numbers, and its flags and places as every player is shown them
class MapSide
{
public:
    explicit MapSide(BgSide::MapRules const& rules) : _rules{rules, rules} {}
    virtual ~MapSide() = default;

    // Once a second; true when a flag, a place or the score changed
    virtual bool Watch(SideMatch const& match, uint32 nowMs) = 0;
    // Fills Places, Flags, Home and Extra for this team, and says what the score asks of it
    virtual BgSide::Aim Read(SideMatch const& match, TeamId team, BgSide::SideState& state) const = 0;
    // The numbers for this pass, and what the state's flags still need; after Read
    virtual BgSide::MapRules Decide(TeamId team, BgSide::Aim const& /*aim*/, BgSide::SideState& /*state*/)
    {
        return _rules[team];
    }

    // A spot as players call it: the bot text's name and its English
    struct Landmark
    {
        char const* Text;
        char const* Name;
        BgSide::Point At;
    };
    virtual std::vector<Landmark> Landmarks(TeamId team) const = 0;

    // Whether bots play the map without a side plan too; a side without either would stand still
    virtual bool HasOldPlay() const { return true; }

    // For a test match: rule:number pairs with commas between them; false when one names no rule or no fit number
    static bool SetRules(BgSide::MapRules& rules, std::string_view order);
    bool SetRules(TeamId team, std::string_view order) { return SetRules(_rules[team], order); }

    // Null for a map that has not moved onto the side plan, and for arenas
    static std::unique_ptr<MapSide> For(Battleground const& bg);

protected:
    static BgSide::Side SideOf(uint8 team, TeamId ours)
    {
        if (team >= PVP_TEAMS_COUNT)
            return BgSide::Side::Nobody;
        return team == ours ? BgSide::Side::Us : BgSide::Side::Them;
    }

    std::array<BgSide::MapRules, PVP_TEAMS_COUNT> _rules;
};

class BattlegroundSide : public MapSide
{
public:
    using MapSide::MapSide;

    bool Watch(SideMatch const& match, uint32 nowMs) final { return Watch(*match.Bg(), nowMs); }
    BgSide::Aim Read(SideMatch const& match, TeamId team, BgSide::SideState& state) const final
    {
        return Read(*match.Bg(), team, state);
    }

protected:
    virtual bool Watch(Battleground const& bg, uint32 nowMs) = 0;
    virtual BgSide::Aim Read(Battleground& bg, TeamId team, BgSide::SideState& state) const = 0;
};

std::unique_ptr<MapSide> MakeWarsongSide();
std::unique_ptr<MapSide> MakeArathiSide();
std::unique_ptr<MapSide> MakeEyeSide();
std::unique_ptr<MapSide> MakeAlteracSide();
std::unique_ptr<MapSide> MakeIsleSide();
std::unique_ptr<MapSide> MakeStrandSide();
std::unique_ptr<MapSide> MakeWintergraspSide(Battlefield& war);

#endif
