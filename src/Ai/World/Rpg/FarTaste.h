/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FARTASTE_H
#define _PLAYERBOT_FARTASTE_H

#include <algorithm>
#include <cstdint>
#include <optional>

#include "ProfessionRules.h"
#include "TraitRules.h"

// Questing-3 QT45 (PLAN 3.2 points 9 to 11; decisions QT.35, QT.36): a bot's taste for a zone, curiosity's and the
// explorer's weight on a move to another zone, and the move's worth per minute. Pure: numbers in, numbers out, every
// number in Numbers. Nothing here remembers a destination, and no term counts other bots (QT.33: the mix table measures
// how evenly zones fill). QT45b (QT.38): the far places are picked with the same factors (PickValue)
namespace Planner
{
namespace FarTaste
{
// QT.36's first numbers. The mix harness (QT45b) prints each at half and double its distance from "no effect"; the
// user sets them from FAR-MIX.md
struct Numbers
{
    float spread{0.2f};           // the taste's standard deviation around 1 for a bot of neutral curiosity
    float curiositySpread{0.5f};  // the most curious bot's spread is this share more, the least curious' less (0.1-0.3)
    float tasteLow{0.5f};         // the taste's limits: 0.5, a zone's quests count half; 1.5, half again
    float tasteHigh{1.5f};
    float curiousTripShare{0.5f};      // the share of the trip's minutes the most curious bot counts; the least: all
    float unseenBonus{0.3f};           // an unseen zone counts up to this share more, for the most curious bot
    float explorerBonus{0.3f};         // a zone counts up to this share more for an explorer, the farther it is ...
    float explorerFullMinutes{60.0f};  // ... in full from a trip of these minutes
    float contentCapMinutes{240.0f};   // a zone's content is credited for at most these minutes at the far route's rate
};

constexpr Numbers FIRST_NUMBERS{};

// The same numbers with every taste at 1: the mix table's arm of distance alone
constexpr Numbers Flat(Numbers numbers)
{
    numbers.spread = 0.0f;
    return numbers;
}

// Another salt than the traits' (TraitRules::SEED_SALT), so a bot's taste is no echo of its traits
constexpr std::uint64_t TASTE_SALT = 0x2B7E151628AED2A6ULL;

// The bot as these rules see it: its guid's low word, its curiosity -1..+1 and whether it has the interest Exploring
struct Bot
{
    std::uint32_t guid{0};
    float curiosity{0.0f};
    bool explorer{false};
};

// A bot without traits is neutral: curiosity 0, no explorer
inline Bot BotOf(std::uint64_t guid, std::optional<TraitRules::BotTraits> const& traits)
{
    Bot bot;
    bot.guid = static_cast<std::uint32_t>(guid);
    if (traits)
    {
        bot.curiosity = TraitRules::Unit(*traits, TraitRules::Trait::Curiosity);
        bot.explorer = ProfessionRules::HasInterest(*traits, TraitRules::Interest::Exploring);
    }
    return bot;
}

inline float Curiosity(Bot const& bot) { return std::clamp(bot.curiosity, -1.0f, 1.0f); }

// The bot's taste spread: `spread` for neutral curiosity, a share curiositySpread more or less at either end
inline float SpreadOf(Bot const& bot, Numbers const& numbers)
{
    return std::max(0.0f, numbers.spread * (1.0f + numbers.curiositySpread * Curiosity(bot)));
}

// The bot's taste for a zone: a factor on the worth of the quests given there (QuestFields::TasteOf), drawn once from
// the bot's guid and the zone (so fixed for both), normal around 1 with the bot's spread and cut at the limits. Zone 0
// (unknown) and a spread of 0: 1
inline float Taste(Bot const& bot, std::uint32_t zone, Numbers const& numbers)
{
    float const spread = SpreadOf(bot, numbers);
    if (!zone || spread <= 0.0f)
        return 1.0f;
    std::uint64_t state = ((static_cast<std::uint64_t>(bot.guid) << 32) | zone) ^ TASTE_SALT;
    float const taste = 1.0f + spread * static_cast<float>(TraitRules::NormalZ(state));
    return std::clamp(taste, numbers.tasteLow, numbers.tasteHigh);
}

// The share of a trip's minutes the bot counts against a move: all for the least curious bot, curiousTripShare for the
// most, linear between (three quarters for a neutral bot with the first numbers); none for an explorer
inline float TripShare(Bot const& bot, Numbers const& numbers)
{
    if (bot.explorer)
        return 0.0f;
    return 1.0f - (1.0f - numbers.curiousTripShare) * (Curiosity(bot) + 1.0f) / 2.0f;
}

inline float CountedTrip(float tripMinutes, Bot const& bot, Numbers const& numbers)
{
    return std::max(0.0f, tripMinutes) * TripShare(bot, numbers);
}

// An unseen zone counts up to unseenBonus more for a curious bot, by its curiosity above neutral; a seen zone and an
// incurious bot's: 1
inline float UnseenFactor(bool unseen, Bot const& bot, Numbers const& numbers)
{
    return unseen ? 1.0f + numbers.unseenBonus * std::max(0.0f, Curiosity(bot)) : 1.0f;
}

// An explorer counts a zone up to explorerBonus more, by the trip's minutes up to explorerFullMinutes; another bot: 1
inline float ExplorerFactor(float tripMinutes, Bot const& bot, Numbers const& numbers)
{
    if (!bot.explorer)
        return 1.0f;
    float const share =
        numbers.explorerFullMinutes > 0.0f ? std::clamp(tripMinutes / numbers.explorerFullMinutes, 0.0f, 1.0f) : 1.0f;
    return 1.0f + numbers.explorerBonus * share;
}

// The zone's factor on a move there: the unseen zone's and the explorer's together
inline float ZoneFactor(float tripMinutes, bool unseen, Bot const& bot, Numbers const& numbers)
{
    return UnseenFactor(unseen, bot, numbers) * ExplorerFactor(tripMinutes, bot, numbers);
}

// The rate a far route earns from arrival: its worth over its minutes after the trip; 0 without a stay
inline float RateOf(float routeWorth, float routeMinutes, float tripMinutes)
{
    float const stay = routeMinutes - tripMinutes;
    return stay > 0.0f && routeWorth > 0.0f ? routeWorth / stay : 0.0f;
}

// A move to a far place: the rate its route earns from arrival (RateOf), the zone's content in worth
// (QuestFields::ZoneContents), the trip's minutes and whether the bot has not seen the zone
struct Move
{
    float rate{0.0f};
    float content{0.0f};
    float tripMinutes{0.0f};
    bool unseen{false};
};

struct MoveWorth
{
    float contentMinutes{0.0f};  // T: the minutes the content lasts at the rate, at most contentCapMinutes
    float countedTrip{0.0f};     // the trip's minutes as the bot counts them (CountedTrip)
    float zoneFactor{1.0f};      // ZoneFactor
    float perMinute{0.0f};       // the move's worth per minute
};

// QT45b (QT.38): the value a far place is picked by, with the bot's own factors and no search of its own: its worth
// (the taste is in its price) per minute of the trip as the bot counts it (CountedTrip) and the priced stay, times the
// zone's factor (ZoneFactor). The least curious bot that is no explorer, in a zone it has seen, gets Route::StopValue's
// worth per minute of trip and stay. No worth or no minutes: 0
inline float PickValue(float worth, float tripMinutes, float stayMinutes, bool unseen, Bot const& bot,
                       Numbers const& numbers)
{
    float const minutes = CountedTrip(tripMinutes, bot, numbers) + std::max(0.0f, stayMinutes);
    if (worth <= 0.0f || minutes <= 0.0f)
        return 0.0f;
    return worth / minutes * ZoneFactor(tripMinutes, unseen, bot, numbers);
}

// PLAN 3.2 point 10: a move is credited with the zone's whole content. Its worth per minute is the rate times
// T / (T + trip), T the minutes the content lasts at the rate (up to contentCapMinutes) and the trip as the bot counts
// it, times the zone's factor. Three hours of content and the whole trip counted: a trip of 10 / 30 / 60 minutes gives
// 0.95 / 0.86 / 0.75 of the rate. No rate or no content: no worth
inline MoveWorth WorthOfMove(Move const& move, Bot const& bot, Numbers const& numbers)
{
    MoveWorth worth;
    worth.countedTrip = CountedTrip(move.tripMinutes, bot, numbers);
    worth.zoneFactor = ZoneFactor(move.tripMinutes, move.unseen, bot, numbers);
    if (move.rate <= 0.0f || move.content <= 0.0f)
        return worth;
    worth.contentMinutes = std::min(move.content / move.rate, numbers.contentCapMinutes);
    if (worth.contentMinutes <= 0.0f)
        return worth;
    worth.perMinute = move.rate * worth.contentMinutes / (worth.contentMinutes + worth.countedTrip) * worth.zoneFactor;
    return worth;
}
}  // namespace FarTaste
}  // namespace Planner

#endif
