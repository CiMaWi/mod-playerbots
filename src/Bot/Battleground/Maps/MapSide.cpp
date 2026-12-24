/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "MapSide.h"

#include <limits>

#include "Battleground.h"
#include "StringConvert.h"
#include "Tokenize.h"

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

struct ChoiceRule
{
    std::string_view Name;
    bool MapRules::*Field;
};

constexpr std::array HEADS_RULES = {HeadsRule{"quietguards", &MapRules::QuietGuards},
                                    HeadsRule{"onlyplaceguards", &MapRules::OnlyPlaceGuards},
                                    HeadsRule{"groupleast", &MapRules::GroupLeast},
                                    HeadsRule{"unseenforce", &MapRules::UnseenForce},
                                    HeadsRule{"homeguards", &MapRules::HomeGuards},
                                    HeadsRule{"leadhomeguards", &MapRules::LeadHomeGuards},
                                    HeadsRule{"hunters", &MapRules::Hunters},
                                    HeadsRule{"fallenhands", &MapRules::FallenHands},
                                    HeadsRule{"escortsbothout", &MapRules::EscortsBothOut},
                                    HeadsRule{"escortspressing", &MapRules::EscortsPressing},
                                    HeadsRule{"escortskeeping", &MapRules::EscortsKeeping},
                                    HeadsRule{"pressminutes", &MapRules::PressMinutes},
                                    HeadsRule{"muster", &MapRules::Muster},
                                    HeadsRule{"musterseconds", &MapRules::MusterSeconds},
                                    HeadsRule{"musterkeeps", &MapRules::MusterKeeps},
                                    HeadsRule{"musterhunt", &MapRules::MusterHunt},
                                    HeadsRule{"shuns", &MapRules::Shuns},
                                    HeadsRule{"runners", &MapRules::Runners},
                                    HeadsRule{"escorts", &MapRules::Escorts},
                                    HeadsRule{"takespare", &MapRules::TakeSpare},
                                    HeadsRule{"rideon", &MapRules::RideOn},
                                    HeadsRule{"groups", &MapRules::Groups},
                                    HeadsRule{"placesforflag", &MapRules::PlacesForFlag},
                                    HeadsRule{"middlehands", &MapRules::MiddleHands},
                                    HeadsRule{"mostforflag", &MapRules::MostForFlag},
                                    HeadsRule{"company", &MapRules::Company},
                                    HeadsRule{"variant", &MapRules::Variant},
                                    HeadsRule{"reliefs", &MapRules::Reliefs},
                                    HeadsRule{"yields", &MapRules::Yields},
                                    HeadsRule{"carrierwaits", &MapRules::CarrierWaits},
                                    HeadsRule{"meetguards", &MapRules::MeetGuards}};
constexpr std::array CHOICE_RULES = {ChoiceRule{"restescorts", &MapRules::RestEscorts},
                                     ChoiceRule{"escortsstick", &MapRules::EscortsStick},
                                     ChoiceRule{"fittesttakes", &MapRules::FittestTakes},
                                     ChoiceRule{"carriertools", &MapRules::CarrierTools},
                                     ChoiceRule{"onelane", &MapRules::OneLane},
                                     ChoiceRule{"quietlane", &MapRules::QuietLane},
                                     ChoiceRule{"musterhome", &MapRules::MusterHome},
                                     ChoiceRule{"waitforrest", &MapRules::WaitForRest},
                                     ChoiceRule{"closeslost", &MapRules::ClosesLost},
                                     ChoiceRule{"restforflag", &MapRules::RestForFlag},
                                     ChoiceRule{"trades", &MapRules::Trades},
                                     ChoiceRule{"carrierturns", &MapRules::CarrierTurns},
                                     ChoiceRule{"presses", &MapRules::Presses},
                                     ChoiceRule{"goeson", &MapRules::GoesOn}};
constexpr std::array NUMBER_RULES = {NumberRule{"killseconds", &MapRules::KillSeconds},
                                     NumberRule{"goalstick", &MapRules::GoalStick},
                                     NumberRule{"foeyards", &MapRules::FoeYards}};

bool SetRule(MapRules& rules, std::string_view name, uint32 value)
{
    for (HeadsRule const& rule : HEADS_RULES)
        if (rule.Name == name)
        {
            rules.*rule.Field = static_cast<uint8_t>(value);
            return value <= std::numeric_limits<uint8_t>::max();
        }
    for (ChoiceRule const& rule : CHOICE_RULES)
        if (rule.Name == name)
        {
            rules.*rule.Field = value != 0;
            return value <= 1;
        }
    for (NumberRule const& rule : NUMBER_RULES)
        if (rule.Name == name)
        {
            rules.*rule.Field = static_cast<float>(value);
            return true;
        }
    return false;
}
}  // namespace

bool MapSide::SetRules(BgSide::MapRules& rules, std::string_view order)
{
    for (std::string_view const token : Acore::Tokenize(order, ',', false))
    {
        size_t const colon = token.find(':');
        Optional<uint32> const value =
            colon == std::string_view::npos ? std::nullopt : Acore::StringTo<uint32>(token.substr(colon + 1));
        if (!value || !SetRule(rules, token.substr(0, colon), *value))
            return false;
    }
    return true;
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
        case BATTLEGROUND_EY:
            return MakeEyeSide();
        case BATTLEGROUND_AV:
            return MakeAlteracSide();
        case BATTLEGROUND_IC:
            return MakeIsleSide();
        case BATTLEGROUND_SA:
            return MakeStrandSide();
        default:
            return nullptr;
    }
}
