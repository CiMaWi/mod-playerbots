/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "MapSide.h"

#include "Battleground.h"

namespace
{
using BgSide::MapRules;

struct HeadsRule
{
    std::string_view Name;
    uint8_t MapRules::*Field;
};

struct NumberRule
{
    std::string_view Name;
    float MapRules::*Field;
};

constexpr std::array HEADS_RULES = {HeadsRule{"quietguards", &MapRules::QuietGuards},
                                    HeadsRule{"onlyplaceguards", &MapRules::OnlyPlaceGuards},
                                    HeadsRule{"groupleast", &MapRules::GroupLeast},
                                    HeadsRule{"unseenforce", &MapRules::UnseenForce},
                                    HeadsRule{"homeguards", &MapRules::HomeGuards},
                                    HeadsRule{"leadhomeguards", &MapRules::LeadHomeGuards},
                                    HeadsRule{"runners", &MapRules::Runners},
                                    HeadsRule{"escorts", &MapRules::Escorts},
                                    HeadsRule{"takespare", &MapRules::TakeSpare},
                                    HeadsRule{"placesforflag", &MapRules::PlacesForFlag}};
constexpr std::array NUMBER_RULES = {NumberRule{"killseconds", &MapRules::KillSeconds},
                                     NumberRule{"goalstick", &MapRules::GoalStick}};
}  // namespace

bool MapSide::SetRule(TeamId team, std::string_view name, float value)
{
    for (HeadsRule const& rule : HEADS_RULES)
        if (rule.Name == name)
        {
            _rules[team].*rule.Field = static_cast<uint8_t>(value);
            return true;
        }
    for (NumberRule const& rule : NUMBER_RULES)
        if (rule.Name == name)
        {
            _rules[team].*rule.Field = value;
            return true;
        }
    return false;
}

std::unique_ptr<MapSide> MapSide::For(Battleground const& bg)
{
    // The map that is played, in a random battleground too
    switch (bg.GetBgTypeID(true))
    {
        case BATTLEGROUND_WS:
            return MakeWarsongSide();
        case BATTLEGROUND_AB:
            return MakeArathiSide();
        default:
            return nullptr;
    }
}
