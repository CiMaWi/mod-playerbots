/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_MONEYNEEDRULES_H
#define _PLAYERBOT_MONEYNEEDRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "ItemWorthRules.h"
#include "PlannerSnapshot.h"
#include "TraitRules.h"

// The planner's money rules: what a copper is worth to a bot, its reserve and the trait weights, with the time and
// need constants. Pure; the planner's value model is GoalModel.h
namespace Planner
{
namespace Goals
{
constexpr std::size_t RANK_KEEP = 5;
constexpr float MIN_OPTION_MINUTES = 0.5f;
constexpr float MIN_FACTOR = 0.1f;  // no trait weight drops a value below this share
constexpr float NOTICEABLE_UNIT = static_cast<float>(TraitRules::NOTICEABLE) / TraitRules::MAX_VALUE;
constexpr float PERCENT_F = 100.0f;
constexpr float SECONDS_PER_MINUTE = 60.0f;

// A minute of the band's usual play in XP; with the band's earning rate e it gives a copper's neutral worth
constexpr std::array<float, WorldTravel::LEVEL_BAND_COUNT> BAND_XP_PER_MINUTE = {150.0f, 450.0f, 900.0f, 1400.0f,
                                                                                 2200.0f};

// The need factor: what a copper is worth in XP, the neutral exchange times a factor of gold against the reserve
constexpr float NEED_BROKE = 4.0f;       // no money at all
constexpr float NEED_AT_RESERVE = 1.0f;  // money equal to the reserve
constexpr float NEED_FLUSH = 0.1f;       // money at FLUSH_RATIO x the reserve or more
constexpr float FLUSH_RATIO = 2.0f;
constexpr float GREED_NEED_SPAN = 1.0f;      // a greedy bot keeps valuing money when flush
constexpr float THRIFT_RESERVE_SPAN = 0.5f;  // a thrifty bot keeps a larger reserve

// Trait weights: factor = 1 + span x trait (-1..+1)
constexpr float CAUTION_SPAN = 0.75f;         // risk weight and the route's caution
constexpr float THOROUGH_ROUTE_SPAN = 0.75f;  // the route's thoroughness
constexpr float CURIOSITY_SPAN = 0.3f;        // unexplored places
constexpr float SOCIAL_SPAN = 0.15f;          // a busy hub: mild attraction or mild dislike
constexpr float CROWD_PER_BOT = 0.05f;        // value lost per bot competing for the same kills or nodes
constexpr float COURTESY_CROWD_SPAN = 0.3f;   // a courteous bot leaves others' mobs alone: crowding costs more
constexpr float PATIENCE_CROWD_SPAN = 0.3f;   // a patient bot waits for contested mobs: crowding costs less
constexpr float GREED_GATHER_SPAN = 0.4f;
constexpr float DRIVE_SESSION_SPAN = 0.5f;  // how long a grinding session lasts

// Risk: raw risk x caution weight; value x 1 / (1 + weighted); refused above RISK_REFUSE
constexpr float RISK_PER_LEVEL_ABOVE = 0.15f;
constexpr float RISK_ELITE = 1.0f;         // per share of elite mobs, solo
constexpr float GROUP_ELITE_SHARE = 0.4f;  // the elite risk left in a group
constexpr float RISK_PER_DEATH = 1.0f;     // per expected death
constexpr float RISK_ENEMY = 0.3f;         // per share of enemy faction presence
constexpr float RISK_REFUSE = 1.0f;

constexpr float GRIND_MINUTES = 20.0f;
constexpr float GATHER_MINUTES = 0.25f;
constexpr std::uint16_t SKILLUP_RANGE = 25;  // a node this close above its requirement still raises the skill
constexpr float SKILLUP_MINUTES = 1.0f;      // a skill point is worth about a minute of the band's play

constexpr float NEAR_VENDOR_MINUTES = 2.0f;
constexpr float VISIT_MINUTES = WorldTravel::STOP_VISIT_MINUTES;
constexpr std::uint32_t ORDER_PRESSURE_PERCENT = 15;  // an orderly bot sells this much earlier, an untidy one later
constexpr std::uint32_t PRESSURE_MIN_PERCENT = 50;    // the floor of the shifted share
constexpr std::uint32_t BAG_BUDGET_PERCENT = 50;

constexpr float DEATH_MINUTES = 5.0f;  // a corpse run
constexpr float REST_MINUTES = 0.5f;
constexpr float MINUTE_MS = 60000.0f;

inline float Factor(float unit, float span) { return std::max(MIN_FACTOR, 1.0f + span * unit); }

// The traits the model reads (-1..+1); a bot without traits is neutral (0, every factor 1)
struct Weights
{
    float drive{0.0f};
    float curiosity{0.0f};
    float caution{0.0f};
    float sociability{0.0f};
    float thrift{0.0f};
    float greed{0.0f};
    float orderliness{0.0f};
    float thoroughness{0.0f};
    float patience{0.0f};
    float courtesy{0.0f};
};

inline Weights FromTraits(Snapshot const& bot)
{
    Weights weights;
    if (!bot.traits)
        return weights;

    TraitRules::BotTraits const& traits = *bot.traits;
    using TraitRules::Trait;
    weights.drive = TraitRules::Unit(traits, Trait::Drive);
    weights.curiosity = TraitRules::Unit(traits, Trait::Curiosity);
    weights.caution = TraitRules::Unit(traits, Trait::Caution);
    weights.sociability = TraitRules::Unit(traits, Trait::Sociability);
    weights.thrift = TraitRules::Unit(traits, Trait::Thrift);
    weights.greed = -TraitRules::Unit(traits, Trait::Generosity);  // LC.47: greed is generosity's low pole
    weights.orderliness = TraitRules::Unit(traits, Trait::Orderliness);
    weights.thoroughness = weights.orderliness;  // LC.47: one trait, the orderly bot is the thorough one
    weights.patience = TraitRules::Unit(traits, Trait::Patience);
    weights.courtesy = TraitRules::Unit(traits, Trait::Courtesy);
    return weights;
}

inline float CautionWeight(Weights const& weights) { return Factor(weights.caution, CAUTION_SPAN); }

struct Need
{
    float exchange{0.0f};  // a copper's neutral worth in XP for the bot's band
    float factor{0.0f};    // the copper weight: exchange x the share for money against the reserve
    std::uint64_t baseReserve{0};
    std::uint64_t reserve{0};    // scaled by thrift
    bool shortOfReserve{false};  // money below the reserve
    float flush{0.0f};           // the share from FLUSH_RATIO x the reserve on (greed's)
};

// The share for money against the reserve (scaled; 0 a real zero, the flush share at any money): NEED_BROKE without
// money, NEED_AT_RESERVE at the reserve, the flush share from FLUSH_RATIO x the reserve on, linear between
inline float NeedShare(std::uint64_t money, std::uint64_t reserve, float flush)
{
    float share = flush;
    if (reserve)
    {
        float const ratio = static_cast<float>(static_cast<double>(money) / static_cast<double>(reserve));
        if (ratio < 1.0f)
            share = NEED_BROKE + (NEED_AT_RESERVE - NEED_BROKE) * ratio;
        else if (ratio < FLUSH_RATIO)
            share = NEED_AT_RESERVE + (flush - NEED_AT_RESERVE) * (ratio - 1.0f) / (FLUSH_RATIO - 1.0f);
    }
    return std::max(share, flush);
}

// e of a bot whose caller holds no measure of it: its band's, through the one reader (an empty measure)
inline float BandEarnCopperPerMinute(std::uint32_t level)
{
    return WorldTravel::CurrentRates(WorldTravel::SlotMeasure{},
                                     WorldTravel::DEFAULT_SLOT_BANDS[WorldTravel::LevelBand(level)])
        .EarnCopperPerMinute;
}

// reserveCopper is upkeep's reserve (NeedGoalBridge), 0 a real zero; earnCopperPerMinute the bot's e as its caller
// holds it (WorldTravel::CurrentRates). A higher e makes a copper worth fewer XP units
inline Need NeedFor(Snapshot const& bot, Weights const& weights, std::uint64_t reserveCopper, float earnCopperPerMinute)
{
    Need need;
    need.exchange = BAND_XP_PER_MINUTE[WorldTravel::LevelBand(bot.level)] / earnCopperPerMinute;
    need.baseReserve = reserveCopper;
    need.reserve =
        static_cast<std::uint64_t>(static_cast<double>(need.baseReserve) * Factor(weights.thrift, THRIFT_RESERVE_SPAN));
    need.shortOfReserve = bot.money < need.reserve;
    need.flush = NEED_FLUSH * Factor(weights.greed, GREED_NEED_SPAN);
    need.factor = need.exchange * NeedShare(bot.money, need.reserve, need.flush);
    return need;
}

// The need at another purse (auction house AH9): the same reserve and traits, the factor for the money the bot holds
// now, so a purchase weighs the gold it has rather than the gold it had when its plan was made
inline Need NeedAt(Need need, std::uint64_t money)
{
    need.shortOfReserve = money < need.reserve;
    need.factor = need.exchange * NeedShare(money, need.reserve, need.flush);
    return need;
}
}  // namespace Goals
}  // namespace Planner

#endif
