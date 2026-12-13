/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "DungeonOffer.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "DungeonCatalog.h"
#include "DungeonVisits.h"
#include "DungeonWishRules.h"
#include "GoalModel.h"
#include "GroupPurposeRules.h"
#include "ObjectGuid.h"
#include "PlannerService.h"
#include "QuestIndex.h"

namespace DungeonOffer
{
namespace
{
// Whether one of the quest's enders stands on the dungeon's map
bool EndsOn(Planner::QuestIndex const& index, Planner::QuestRecord const& quest, std::uint32_t mapId)
{
    return std::any_of(quest.enders.begin(), quest.enders.end(), [&index, mapId](std::uint32_t place)
                       { return place < index.places.size() && index.places[place].mapId == mapId; });
}

// The quest's reward upgrade in tenths of a weighted level (the snapshot's sorted pairs), 0 without one
std::uint32_t UpgradeOf(Planner::Snapshot const& bot, std::uint32_t quest)
{
    auto const it = std::lower_bound(bot.upgrades.begin(), bot.upgrades.end(), quest,
                                     [](std::pair<std::uint32_t, std::uint32_t> const& entry, std::uint32_t id)
                                     { return entry.first < id; });
    return it != bot.upgrades.end() && it->first == quest ? it->second : 0;
}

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
    DungeonCatalog::Entry const* const entry = catalogue ? catalogue->Find(offer.target) : nullptr;
    if (!entry)
        return 0.0f;

    // The dungeon quests the bot holds or may take there, each once: an ender of theirs stands on the dungeon's map
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    std::vector<DungeonWish::DungeonQuest> quests;
    if (index)
    {
        auto const consider = [&](std::uint32_t id)
        {
            Planner::QuestRecord const* const record = index->Find(id);
            if (!record || !record->Has(Planner::QuestFlag::DUNGEON_ENDER) || !EndsOn(*index, *record, entry->mapId))
                return;
            if (std::any_of(quests.begin(), quests.end(),
                            [record](DungeonWish::DungeonQuest const& held) { return held.quest == record; }))
                return;
            // No class bonus: the job's is not in the snapshot, and it only orders offers among themselves
            quests.push_back({record, UpgradeOf(bot, id), 0.0f});
        };
        for (Planner::QuestSlot const& slot : bot.quests)
            consider(slot.quest);
        for (std::uint32_t const id : bot.takeable)
            consider(id);
    }

    DungeonWish::Bot facts;
    facts.level = bot.level;
    // A normal five-player dungeon binds nobody beyond its run; heroic lockouts come with heroics (WD10)
    facts.lockedOut = false;
    facts.firstVisit = !DungeonVisits::Finished(ObjectGuid(bot.bot).GetCounter(), entry->row.id);
    facts.strength = bot.strength;
    facts.quests = quests;

    DungeonWish::Tuning const tuning;
    DungeonCatalog::Team const team = bot.team ? DungeonCatalog::Team::Horde : DungeonCatalog::Team::Alliance;
    // The walk is the offer's, to the meeting place (AddOffers answered no_way before a provider for none); the
    // entrance's trip is the party's after Ready (WD6a)
    DungeonWish::Dungeon const dungeon = DungeonCatalog::ToWish(*entry, team, offer.tierOpen, offer.walkMinutes);
    DungeonWish::JoinerParts const parts = DungeonWish::JoinerPartsOf(dungeon, facts, offer.friendAsker, tuning);
    reasons.quests = parts.quests;
    reasons.parts = PartsOf(parts);
    return parts.Sum();
}
}  // namespace

void Register() { Planner::Goals::OfferWorths()[static_cast<std::size_t>(GroupPurposeRules::Kind::Dungeon)] = Worth; }
}  // namespace DungeonOffer
