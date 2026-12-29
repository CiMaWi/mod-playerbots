/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "DungeonOffer.h"

#include <cstdint>
#include <memory>
#include <vector>

#include "DungeonCatalog.h"
#include "DungeonVisits.h"
#include "DungeonWishRules.h"
#include "GoalModel.h"
#include "GroupPurposeRules.h"
#include "ObjectGuid.h"
#include "PlannerIndexViews.h"
#include "QuestIndex.h"

namespace DungeonOffer
{
namespace
{
std::uint8_t PartsOf(DungeonWish::JoinerParts const& parts)
{
    std::uint8_t bits = 0;
    if (parts.quests > 0.0f)
        bits |= Planner::Goals::OFFER_REASON_QUEST;
    if (parts.gear > 0.0f)
        bits |= Planner::Goals::OFFER_REASON_GEAR;
    if (parts.firstVisit > 0.0f)
        bits |= Planner::Goals::OFFER_REASON_FIRST_VISIT;
    if (parts.friendAsker > 0.0f)
        bits |= Planner::Goals::OFFER_REASON_FRIEND;
    return bits;
}

// The joiner's worth: its reasons' parts, 0 without a reason or without the dungeon in the catalogue
float Worth(Planner::Goals::JoinOffer const& offer, Planner::Snapshot const& bot, Planner::Goals::OfferReasons& reasons)
{
    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
    DungeonCatalog::Entry const* const entry = catalogue ? catalogue->FindAny(offer.target) : nullptr;
    if (!entry)
        return 0.0f;

    // The dungeon quests the bot holds or may take there, each once (the asker's option counts the same: WD5e)
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    std::vector<DungeonWish::DungeonQuest> const quests =
        index ? DungeonWish::QuestsOn(*index, bot, entry->mapId) : std::vector<DungeonWish::DungeonQuest>{};

    DungeonWish::Bot facts;
    facts.level = bot.level;
    // A normal five-player dungeon binds nobody beyond its run; heroic lockouts come with heroics (WD10). Assembly
    // offers no raid to a bot saved elsewhere
    facts.lockedOut = false;
    facts.firstVisit = !DungeonVisits::Finished(ObjectGuid(bot.bot).GetCounter(), entry->row.id);
    facts.strength = bot.strength;
    facts.quests = quests;

    DungeonWish::Tuning const tuning;
    DungeonCatalog::Team const team = bot.team ? DungeonCatalog::Team::Horde : DungeonCatalog::Team::Alliance;
    // The walk is the offer's, to the meeting place (AddOffers answered no_way before a provider for none); the
    // entrance's trip is the party's after Ready (WD6a)
    DungeonWish::Dungeon const dungeon = DungeonCatalog::ToWish(*entry, team, offer.tierOpen, offer.walkMinutes);
    DungeonWish::JoinerParts const parts = offer.kind == static_cast<std::uint8_t>(GroupPurposeRules::Kind::Raid)
                                               ? DungeonWish::JoinerReasons(facts, offer.friendAsker, tuning)
                                               : DungeonWish::JoinerPartsOf(dungeon, facts, offer.friendAsker, tuning);
    reasons.quests = parts.quests;
    reasons.parts = PartsOf(parts);
    return parts.Sum();
}
}  // namespace

void Register()
{
    Planner::Goals::OfferWorths()[static_cast<std::size_t>(GroupPurposeRules::Kind::Dungeon)] = Worth;
    Planner::Goals::OfferWorths()[static_cast<std::size_t>(GroupPurposeRules::Kind::Raid)] = Worth;
}
}  // namespace DungeonOffer
