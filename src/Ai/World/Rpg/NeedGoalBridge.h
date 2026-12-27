/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_NEEDGOALBRIDGE_H
#define _PLAYERBOT_NEEDGOALBRIDGE_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "GoalModel.h"
#include "UpkeepNeedRules.h"

// Upkeep's needs list as the goal model reads it (upkeep plan WU16, §3.10): the reserve feeds WT14's need factor and
// WT2's bag rule, the shortfall names what the bot is short for. One list of needs (WU.4): money-making stays a goal,
// the shortfall only raises what copper is worth. Pure, std only: any thread
namespace Planner
{
namespace NeedBridge
{
// NQ7: the journeys a job may search for a pressing training's class trainers, one per map at most, on a cap of their
// own (JobTravel's cap), so the trainer never takes a search from the class quests' givers
constexpr std::size_t TRAINER_SEARCHES = 4;

// NR14 (NR.14): a need worth a trip of its own that the gold pays, by upkeep's rule (Goals::OwnStop)
struct OwnNeed
{
    bool due{false};
    std::uint32_t target{0};
    Place place;
};

struct NeedInputs
{
    std::uint64_t reserveCopper{0};  // unscaled: the goal model scales it by thrift as the needs rules do
    std::uint64_t shortfallCopper{0};
    std::uint64_t marketKept{0};     // Goals::Situation::bagKept (UpkeepNeeds::MarketKept)
    std::string shortKind;           // the largest unpaid part's kind word (Upkeep::KindWord): NeedShort's src
    std::string shortText;           // "12g 0s 0c short for journeyman riding"
    OwnNeed training;                // TrainingLevel pressing
    OwnNeed riding;                  // RidingErrandDue
    OwnNeed pet;                     // PetErrandDue
    StockMask stockWanted{0};        // NQ32: Goals::Situation::stockWanted
    bool trainingWanted{false};      // NQ32: TrainingLevel wanted
    UpkeepNeeds::Lesson lesson;      // planner-9 PR2: Goals::Situation::lesson
    std::uint32_t ridingTrainer{0};  // Goals::Situation::ridingTrainer
};

struct ReservePart
{
    std::uint64_t copper{0};  // unscaled
    UpkeepKind kind{UpkeepKind::Gold};
    std::string name;
};

// The reserve's parts in the fixed order the gold pays them (§3.3)
inline std::vector<ReservePart> PartsOf(UpkeepNeeds::NeedList const& list)
{
    using UpkeepNeeds::NeedOrder;
    std::vector<ReservePart> parts;
    if (list.reserveRepair)
        parts.push_back({list.reserveRepair, UpkeepKind::Repair, "repair"});
    if (list.reserveTraining)
        parts.push_back({list.reserveTraining, UpkeepKind::TrainerSpell, "training"});
    for (UpkeepNeeds::Need const& need : list.needs)
        if (need.copper && need.order != NeedOrder::Repair && need.order != NeedOrder::Training &&
            need.order != NeedOrder::Riding && need.order != NeedOrder::Pet && need.order != NeedOrder::Use &&
            need.order != NeedOrder::Profession && need.order != NeedOrder::Market && need.order != NeedOrder::PvpGear)
            parts.push_back({need.copper, need.kind, UpkeepNeeds::OrderWord(need.order)});
    if (list.reserveRiding)
    {
        std::string name = "riding";
        for (UpkeepNeeds::RankValue const& rank : list.ranks)
            if (rank.reserved && rank.rank.name)
            {
                name = rank.rank.name;
                break;
            }
        parts.push_back({list.reserveRiding, UpkeepKind::Riding, name});
    }
    if (list.reserveProfession)
        parts.push_back({list.reserveProfession, UpkeepKind::Profession, "professions"});
    return parts;
}

inline NeedInputs InputsOf(UpkeepNeeds::NeedList const& list)
{
    NeedInputs inputs;
    inputs.reserveCopper =
        list.reserveRepair + list.reserveStock + list.reserveTraining + list.reserveRiding + list.reserveProfession;
    inputs.shortfallCopper = list.shortfall;
    inputs.marketKept = UpkeepNeeds::MarketKept(list);
    for (UpkeepNeeds::Need const& need : list.needs)
    {
        // The stops of their own (NR14): upkeep's rules decide, the goal model offers the trip. Wanted training makes
        // none: it rides on a stop the bot makes anyway (NQ.20)
        if (need.kind == UpkeepKind::TrainerSpell &&
            UpkeepNeeds::TrainingLevel(need) >= WorldTravel::NeedLevel::Pressing && !inputs.training.due)
            inputs.training = {true, need.trainer, {}};
        else if (UpkeepNeeds::RidingErrandDue(need) && !inputs.riding.due)
        {
            inputs.riding = {true, need.trainer ? need.trainer : need.vendor, {}};
            inputs.ridingTrainer = need.trainer;
        }
        else if (UpkeepNeeds::PetErrandDue(need) && !inputs.pet.due)
            inputs.pet = {true, need.beast, need.beastAt};
        // NQ32: wanted training rides on a trainer at hand (Goals::Situation::trainingWanted)
        if (need.kind == UpkeepKind::TrainerSpell && UpkeepNeeds::TrainingLevel(need) == WorldTravel::NeedLevel::Wanted)
            inputs.trainingWanted = true;
        if (need.kind == UpkeepKind::TrainerSpell && !inputs.lesson.trainer)
            inputs.lesson = {need.trainer, need.lastSpell};
    }
    // NQ32: the wanted stock kinds the gold pays (a stock need's due is its level wanted); the mount is riding's
    inputs.stockWanted = UpkeepNeeds::PayableKinds(list, true) & ~StockBit(UpkeepStock::Mount);
    if (!list.shortfall)
        return inputs;

    // The gold pays the parts in order; the part it leaves most unpaid names the shortfall
    std::uint64_t left = list.money;
    std::uint64_t most = 0;
    ReservePart const* largest = nullptr;
    std::vector<ReservePart> const parts = PartsOf(list);
    for (ReservePart const& part : parts)
    {
        std::uint64_t const scaled = UpkeepNeeds::Scaled(list, part.copper);
        std::uint64_t const paid = std::min(scaled, left);
        left -= paid;
        if (scaled - paid > most)
        {
            most = scaled - paid;
            largest = &part;
        }
    }
    inputs.shortKind = largest ? Upkeep::KindWord(largest->kind) : Upkeep::KindWord(UpkeepKind::Gold);
    inputs.shortText = UpkeepNeeds::Money(list.shortfall) + " short for " + (largest ? largest->name : "the reserve");
    return inputs;
}

// Planner-5 PY14: a shop errand goes only to a vendor that sells the wanted item. The shop stops found by the wanted
// kind are only the cheap first filter; those whose entry `cover` (UpkeepNeeds::VendorCover) does not name go. Sell and
// repair stops of the same vendor stay
inline void DropUncoveredShops(Goals::Situation& situation,
                               std::unordered_map<std::uint32_t, Planner::StockMask> const& cover)
{
    auto const uncovered = [&cover](WorldTravel::WantedService const& service)
    { return service.Kind == WorldTravel::ErrandKind::Shop && !cover.count(service.Entry); };
    std::erase_if(situation.wantedServices, uncovered);
    std::erase_if(situation.servicePlaces, uncovered);
}

// Planner-9 PR2: a lesson's places are only the trainers that sell it (UpkeepNeeds::Serves); the other services stay
inline void DropUnsoldLessons(Goals::Situation& situation, UpkeepIndex const& index, std::uint8_t cls,
                              UpkeepNeeds::Lesson const& lesson)
{
    auto const unsold = [&](WorldTravel::WantedService const& service)
    {
        return service.Kind == WorldTravel::ErrandKind::Train &&
               !UpkeepNeeds::EntryServes(index, service.Entry, cls, lesson);
    };
    std::erase_if(situation.wantedServices, unsold);
    std::erase_if(situation.servicePlaces, unsold);
}

inline void Fill(Goals::Situation& situation, NeedInputs const& inputs)
{
    situation.reserveCopper = inputs.reserveCopper;
    situation.bagKept = inputs.marketKept;
    situation.shortfallCopper = inputs.shortfallCopper;
    situation.shortKind = inputs.shortKind;
    situation.shortText = inputs.shortText;
    situation.stockWanted = inputs.stockWanted;
    situation.trainingWanted = inputs.trainingWanted;
    situation.lesson = inputs.lesson;
    situation.ridingTrainer = inputs.ridingTrainer;
    // The walk and its safety are the map thread's (OwnStop)
    auto const own = [](Goals::OwnStop& stop, OwnNeed const& need)
    {
        stop.due = need.due;
        stop.target = need.target;
        stop.place = need.place;
    };
    own(situation.training, inputs.training);
    own(situation.riding, inputs.riding);
    own(situation.pet, inputs.pet);
}

// NQ7: of the places picked, at most TRAINER_SEARCHES of them, the one with the fewest minutes by the journey
// (`travel`; without it the walk seen), a sick bot's safe one before the others; null: no route to any
inline Goals::StopSeen const* NearestByJourney(std::vector<Goals::StopSeen const*> const& picks, Place const& position,
                                               TravelCost const& travel, float& bestMinutes)
{
    Goals::StopSeen const* best = nullptr;
    bestMinutes = -1.0f;
    for (std::size_t i = 0; i < std::min(picks.size(), TRAINER_SEARCHES); ++i)
    {
        Goals::StopSeen const* const pick = picks[i];
        float minutes = pick->walkMinutes;
        if (travel)
        {
            float const seconds = travel(position, pick->place);
            minutes = std::isfinite(seconds) && seconds >= 0.0f ? seconds / Goals::SECONDS_PER_MINUTE : -1.0f;
        }
        if (minutes < 0.0f || !std::isfinite(minutes))
            continue;
        if (!best || (pick->safe && !best->safe) || (pick->safe == best->safe && minutes < bestMinutes))
        {
            best = pick;
            bestMinutes = minutes;
        }
    }
    return best;
}

// Class combat 2 KD4b: the runeforge of a due rune, priced as the class trainer is; no route leaves the trip out
inline void PlaceRuneStop(Goals::Situation& situation, Place const& position, TravelCost const& travel = {})
{
    if (!situation.rune.due)
        return;
    std::vector<Goals::StopSeen const*> picks;
    for (Goals::StopSeen const& forge : situation.forgesSeen)
        picks.push_back(&forge);
    float minutes = -1.0f;
    if (Goals::StopSeen const* const best = NearestByJourney(picks, position, travel, minutes))
    {
        situation.rune.walkMinutes = minutes;
        situation.rune.place = best->place;
        situation.rune.entry = best->entry;
    }
}

// The walk to each due stop of its own (after Fill), to the stop the errand start plans for that need
// (NewRpgErrandStart): a class trainer of the bot's class with the need's key or one that teaches its highest waiting
// spell; a riding trainer that teaches the rank, else a vendor in reach that sells the rank's mount; the beast's spawn
// within the errand walk. From the map thread's stops seen (nearest first), a sick bot's nearest safe one before the
// others; none in reach leaves the walk unknown (-1), and no trip is offered.
// NQ7 (NQ.20): the class trainer's minutes are the journey's (`travel`, the job's route cost: roads, flights, ships,
// the stone, any continent): each map's nearest seen trainer that serves the need, at most TRAINER_SEARCHES of them,
// the fewest minutes wins. No route or past the cap leaves that trainer out, never a guess. Without a travel cost
// (the graph not ready) the walk on the bot's own map stands in
inline void PlaceOwnStops(Goals::Situation& situation, UpkeepNeeds::NeedList const& list, UpkeepIndex const& index,
                          std::uint8_t race, std::uint8_t cls, Place const& position, float runSpeed,
                          TravelCost const& travel = {})
{
    auto const place = [](Goals::OwnStop& stop, std::vector<Goals::StopSeen> const& seen, auto const& serves)
    {
        Goals::StopSeen const* best = nullptr;
        for (Goals::StopSeen const& candidate : seen)
            if ((!best || (candidate.safe && !best->safe)) && serves(candidate.entry))
                best = &candidate;
        if (best)
        {
            stop.walkMinutes = best->walkMinutes;
            stop.safe = best->safe;
        }
    };
    auto const taughtBy = [&index](std::uint32_t entry, auto const& teaches)
    {
        return std::any_of(
            index.trainers.begin(), index.trainers.end(), [entry, &teaches](UpkeepTrainer const& trainer)
            { return teaches(trainer) && std::binary_search(trainer.entries.begin(), trainer.entries.end(), entry); });
    };
    UpkeepNeeds::Need const* training = nullptr;
    UpkeepNeeds::Need const* riding = nullptr;
    UpkeepNeeds::Need const* pet = nullptr;
    for (UpkeepNeeds::Need const& need : list.needs)
        if (need.kind == UpkeepKind::TrainerSpell &&
            UpkeepNeeds::TrainingLevel(need) >= WorldTravel::NeedLevel::Pressing && !training)
            training = &need;
        else if (UpkeepNeeds::RidingErrandDue(need) && !riding)
            riding = &need;
        else if (UpkeepNeeds::PetErrandDue(need) && !pet)
            pet = &need;
    if (training && situation.training.due)
    {
        auto const serves = [&](std::uint32_t entry)
        { return UpkeepNeeds::EntryServes(index, entry, cls, {training->trainer, training->lastSpell}); };
        // Each map's pick: its first serving trainer, a sick bot's first safe one before it
        std::vector<Goals::StopSeen const*> picks;
        for (Goals::StopSeen const& candidate : situation.classTrainersSeen)
        {
            if (!serves(candidate.entry))
                continue;
            auto const sameMap = std::find_if(picks.begin(), picks.end(), [&candidate](Goals::StopSeen const* pick)
                                              { return pick->place.map == candidate.place.map; });
            if (sameMap == picks.end())
                picks.push_back(&candidate);
            else if (candidate.safe && !(*sameMap)->safe)
                *sameMap = &candidate;
        }
        float bestMinutes = -1.0f;
        if (Goals::StopSeen const* const best = NearestByJourney(picks, position, travel, bestMinutes))
        {
            situation.training.walkMinutes = bestMinutes;
            situation.training.safe = best->safe;
            situation.training.place = best->place;  // NQ25: the trip's first stop, whatever its distance
            situation.training.entry = best->entry;
        }
    }
    if (riding && situation.riding.due && riding->trainer)
        place(situation.riding, situation.trainersSeen,
              [&](std::uint32_t entry)
              {
                  return taughtBy(entry,
                                  [&](UpkeepTrainer const& trainer)
                                  {
                                      return trainer.kind == TrainerKind::Mount &&
                                             UpkeepNeeds::Teaches(index, trainer, riding->item);
                                  });
              });
    else if (riding && situation.riding.due)
        if (UpkeepNeeds::RankValue const* const rank = UpkeepNeeds::BoughtRank(list, riding->item))
            place(situation.riding, situation.mountVendorsSeen,
                  [&](std::uint32_t entry) { return UpkeepNeeds::MountSoldBy(index, race, cls, *rank, entry) != 0; });
    if (pet && situation.pet.due && pet->beastAt.map == position.map)
    {
        float const dx = pet->beastAt.x - position.x;
        float const dy = pet->beastAt.y - position.y;
        float const dz = pet->beastAt.z - position.z;
        float const minutes = WorldTravel::WalkMinutes(std::sqrt(dx * dx + dy * dy + dz * dz), runSpeed);
        if (minutes <= WorldTravel::ERRAND_MAX_WALK_MINUTES)
            situation.pet.walkMinutes = minutes;
    }
}
}  // namespace NeedBridge
}  // namespace Planner

#endif
