/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#include "NewRpgOutdoorPvP.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <list>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "BotMotion.h"
#include "BotTravel.h"
#include "CheckMountStateAction.h"
#include "DBCStores.h"
#include "GameObject.h"
#include "GroundRules.h"
#include "Group.h"
#include "GroupPurposeMgr.h"
#include "GroupReference.h"
#include "ItemUsePacket.h"
#include "MountRules.h"
#include "NewRpgHelpers.h"
#include "NewRpgStatusEnd.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "ObjectiveBoard.h"
#include "ObjectiveCatalog.h"
#include "ObjectiveMemory.h"
#include "ObjectiveQuests.h"
#include "ObjectiveRunRules.h"
#include "ObjectiveTownRules.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PvpFlag.h"
#include "ReachRule.h"
#include "Spell.h"
#include "SpellHistory.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StatusEndRules.h"
#include "Timer.h"
#include "WorldLog.h"
#include "WorldLogTypes.h"
#include "WorldPacket.h"
#include "WorldPvp.h"
#include "WorldPvpConfig.h"
#include "WorldSession.h"

namespace
{
using Visit = NewRpgInfo::OutdoorPvP;

constexpr float INSIDE_SHARE = 0.9f;    // of the radius: within it the bot counts as inside (the core measures in 3D)
constexpr float SPOT_MIN_SHARE = 0.1f;  // a spot lies this far from the point at least, and at most
constexpr float SPOT_MAX_SHARE = 0.6f;
constexpr float DEATH_SHARE = 1.5f;  // a death this near the point is one at the objective
constexpr int SPOT_TRIES = 4;
constexpr uint32 LOOK_MS = 1000;
constexpr uint32 SETTLE_MS = 2500;           // after a change the board shows it for sure (it is read once a second)
constexpr float LOAD_REACH_YARDS = 4.0f;     // it clicks a load from this near (the core allows INTERACTION_DISTANCE)
constexpr float SOURCE_REACH_YARDS = 20.0f;  // from this near it sees whether a load lies at a source
constexpr float GIVER_SIGHT_YARDS = 15.0f;   // the walk to a quest's giver ends this near its place
constexpr float GIVER_SEARCH_YARDS = 40.0f;  // it may have walked off its place
constexpr float GIVER_REACH_YARDS = 3.0f;
constexpr uint32 GIVER_WAIT_MS = 2 * MINUTE * IN_MILLISECONDS;
constexpr uint32 GIVER_GAP_MS = 10 * IN_MILLISECONDS;  // longer between two ticks, and the bot was busy elsewhere
constexpr float DEPOT_REACH_YARDS = 2.0f;              // the depots' triggers have a radius of 4
constexpr uint32 ACT_AGAIN_MS = 3 * IN_MILLISECONDS;   // after a click or a hand-in the server has answered by then
constexpr uint8 TAKE_TRIES = 3;
constexpr uint32 AT_SITE_MS = 60 * IN_MILLISECONDS;   // at a roost, for one click and its cast
constexpr float SITE_REACH_YARDS = 12.0f;             // the walk to a roost ends this near its place
constexpr float SITE_SEARCH_YARDS = 40.0f;            // its wagon and its ruin stand beside it
constexpr uint32 BOMB_MS = 1000;                      // between two bombs
constexpr uint32 BURN_MS = 6 * IN_MILLISECONDS;       // a bomb's fall and its burn
constexpr uint32 SPOT_MIN_MS = 15 * IN_MILLISECONDS;
constexpr uint32 SPOT_MAX_MS = 45 * IN_MILLISECONDS;
constexpr uint32 LOST_WAIT_MS = 6 * IN_MILLISECONDS;  // the steps aside after a way that failed
constexpr float LOST_STEP_YARDS = 30.0f;              // beyond the range in which its spot refuses a new start
constexpr uint32 STAND_MIN_MS = 2 * IN_MILLISECONDS;
constexpr uint32 STAND_MAX_MS = 4 * IN_MILLISECONDS;

Visit* VisitOf(PlayerbotAI* botAI) { return std::get_if<Visit>(&botAI->rpgInfo.data); }

uint32 Now() { return std::max<uint32>(getMSTime(), 1); }

// The area can be worked on this server now
bool IsOn(Objectives::Area area) { return sPlayerbotAIConfig.WorldPvp.Enable && ObjectiveCatalog::Usable(area); }

// What a visit holds from its start to its end (EndVisit): the wish for the PvP flag, without which the core counts no
// one at a point, the wish to hold what it came for, which makes it readier to fight, and a seat among the area's
// visitors. Free to repeat
void Attend(PlayerbotAI* botAI, Visit& data)
{
    WorldPvp::Raise(botAI, WorldPvp::FlagReason::Objective);
    // Not a carrier: it has a load to bring home and starts no fight more readily than elsewhere
    WorldPvp::NoteObjective(botAI, !data.carrying);
    data.seat.Take(data.area, static_cast<uint8>(botAI->GetBot()->GetTeamId()));
}

uint32 Since(uint32 since, uint32 now) { return since ? getMSTimeDiff(since, now) : 0; }

Objectives::RunFacts FactsOf(Player* bot, Visit const& data, uint32 now)
{
    Objectives::RunFacts facts;
    facts.side = static_cast<uint8>(bot->GetTeamId());
    facts.inside = data.inside;
    facts.owner = data.owner;
    facts.locked = data.locked;
    facts.switchedOff = !IsOn(data.area);
    facts.grouped = NewRpgOutdoorPvpAction::WithUnflaggedPerson(bot);
    facts.deaths = data.deaths;
    facts.walkMs = Since(data.setOutMs, now);
    facts.stillMs = Since(data.progressMs, now);
    facts.visitMs = Since(data.arrivedMs, now);
    facts.stayMs = data.stayMs;
    facts.wayMs = data.wayMs;
    return facts;
}

bool Inside(Player* bot, Objectives::AreaRow const& row, uint8 point, float share)
{
    if (point >= row.points.size() || bot->GetMapId() != row.map)
        return false;
    Objectives::Point const& place = row.points[point];
    return bot->GetExactDist(place.x, place.y, place.z) <= share * ObjectiveCatalog::RadiusOf(row.area, point);
}

// The points the bot's quests lack (ObjectiveQuests::Wanted), on a visit for them
uint8 Wanted(Player* bot, Visit const& data, Objectives::AreaRow const& row)
{
    return data.quests ? ObjectiveQuests::Wanted(bot, row) : uint8(0);
}

bool Fetches(Visit const& data) { return data.quests && !data.gotQuests; }

// What opens the object for the bot, as its client would pick it: a spell it knows for the object's kind of lock, else
// the configured one for plain objects (OpenLootAction::GetOpeningSpell does the same for loot)
uint32 OpeningSpell(Player* bot, GameObject const* object)
{
    LockEntry const* const lock = sLockStore.LookupEntry(object->GetGOInfo()->GetLockId());
    if (!lock)
        return sPlayerbotAIConfig.OpenGoSpell;
    for (uint8 at = 0; at < MAX_LOCK_CASE; ++at)
    {
        if (lock->Type[at] != LOCK_KEY_SKILL)
            continue;
        for (auto const& [spellId, known] : bot->GetSpellMap())
        {
            SpellInfo const* const info =
                known->State != PLAYERSPELL_REMOVED && known->Active ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
            if (!info)
                continue;
            for (SpellEffectInfo const& effect : info->GetEffects())
                if (effect.Effect == SPELL_EFFECT_OPEN_LOCK && static_cast<uint32>(effect.MiscValue) == lock->Index[at])
                    return spellId;
        }
    }
    return sPlayerbotAIConfig.OpenGoSpell;
}

bool AtDepot(Player* bot, Objectives::AreaRow const& row)
{
    AreaTrigger const* const trigger = sObjectMgr->GetAreaTrigger(row.depots[bot->GetTeamId()].trigger);
    return trigger && bot->IsInAreaTriggerRadius(trigger);
}

Objectives::CarryFacts CarryFactsOf(Player* bot, Visit const& data, Objectives::AreaRow const& row, uint32 now)
{
    Objectives::CarryFacts facts;
    facts.carrying = bot->HasAura(row.load.aura);
    facts.atDepot = facts.carrying && AtDepot(bot, row);
    facts.loadInSight = !data.load.IsEmpty();
    facts.placeLeft =
        Objectives::ChooseSource(ObjectiveCatalog::SourcesOf(row.area), data.looked, 0.0f, 0.0f).has_value();
    facts.goesOn = !data.single && Objectives::GoesOn(data.taken, Wanted(bot, data, row) != 0);
    facts.switchedOff = !IsOn(row.area);
    facts.grouped = NewRpgOutdoorPvpAction::WithUnflaggedPerson(bot);
    facts.delivered = data.taken;
    facts.deaths = data.deaths;
    facts.stepMs = Since(data.setOutMs, now);
    facts.visitMs = Since(data.arrivedMs, now);
    facts.stayMs = data.stayMs;
    facts.wayMs = data.wayMs;
    return facts;
}

// What the zone shows the bot now; outside the zone nothing. Its memory is the wish's: a visit that has set out goes
// and looks, and no remembered state ends it before that
Objectives::AreaState Seen(PlayerbotAI* botAI, Objectives::AreaRow const& row)
{
    if (botAI->GetBot()->GetZoneId() != row.zone)
        return {};
    return ObjectiveBoard::See(botAI, row.area).value_or(Objectives::AreaState());
}

// One `objective` decision row (WorldLogTypes.h)
void Note(Player* bot, Visit const& data, std::string_view choice, std::string_view reason, float value)
{
    Objectives::AreaRow const& row = Objectives::RowOf(data.area);
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Objective, choice, reason, value,
                       {{row.word, static_cast<float>(static_cast<uint8>(row.area))}},
                       data.point < row.points.size()        ? row.points[data.point].entry
                       : row.work == Objectives::Work::Plant ? row.standards[bot->GetTeamId()].scout
                                                             : row.load.source);
}

// The place the visit walks to is not its goal any more: its trip ends, and its end is read at once, so that no later
// walk takes it for its own
void DropTrip(PlayerbotAI* botAI, char const* text)
{
    BotTravel& travel = botAI->GetTravel();
    if (!travel.Trip() || travel.TripHolder() != static_cast<uint32>(RPG_OUTDOOR_PVP) || botAI->GetBot()->IsInFlight())
        return;
    RpgStatus::TripEnded(botAI, StatusEnd::Outcome::Interrupted, {.word = "objective", .text = text});
    RpgStatus::TakeTripEnd(botAI);
}

bool StandardIsDue(PlayerbotAI* botAI, Visit const& data, Objectives::AreaRow const& row)
{
    return row.work == Objectives::Work::Plant && !data.single && !data.noStandard &&
           Objectives::StandardDue(Seen(botAI, row), static_cast<uint8>(botAI->GetBot()->GetTeamId()));
}

// The visit's point has become the side's. One that was so before the bot worked there is no result of its own
void CountPoint(PlayerbotAI* botAI, Visit& data, Objectives::AreaRow const& row)
{
    if (data.point >= row.points.size() || !data.workedMs)
        return;
    data.workedMs = 0;
    ++data.taken;
    ++botAI->objectiveMemory.results;
    Note(botAI->GetBot(), data, "taken", row.points[data.point].word, data.taken);
}
}  // namespace

bool NewRpgOutdoorPvpAction::Execute(Event /*event*/)
{
    Visit* const visit = VisitOf(botAI);
    if (!visit)
        return false;
    Visit& data = *visit;
    uint32 const now = Now();
    if (data.area >= Objectives::Area::Count)
    {
        Objectives::AreaRow const* const here = Objectives::RowOfZone(bot->GetZoneId());
        if (!here)
        {
            RpgStatus::End(botAI, StatusEnd::Outcome::Abandoned, {.word = "no_area"});
            return true;
        }
        data.area = here->area;
    }
    Attend(botAI, data);
    Objectives::AreaRow const& row = Objectives::RowOf(data.area);
    if (data.party && PartyOver(data, row, now))
        return true;
    if (std::optional<bool> const fetching = FetchQuests(data, row, now))
        return *fetching;
    if (row.work == Objectives::Work::Carry)
        return Carry(data, row, now);
    if (std::optional<bool> const planting = PlantStandard(data, row, now))
        return *planting;
    if (std::optional<bool> const town = WorkTown(data, row, now))
        return *town;
    if (data.point == Visit::NO_POINT && !Choose(data, row, now))
    {
        if (data.taken)
            RpgStatus::End(botAI, StatusEnd::Outcome::Finished, {.word = "taken"});
        else
            RpgStatus::End(botAI, StatusEnd::Outcome::Abandoned, {.word = "nothing_to_do"});
        return true;
    }
    if (!data.setOutMs)
        data.setOutMs = now;
    data.progressMs = data.progressMs ? Objectives::Paused(data.progressMs, data.tickMs, now) : 0;
    data.tickMs = now;
    Look(data, row, now);

    Objectives::Verdict const verdict = Objectives::Judge(FactsOf(bot, data, now));
    switch (verdict.step)
    {
        case Objectives::Step::End:
            RpgStatus::End(botAI, verdict.outcome, {.word = verdict.word});
            return true;
        case Objectives::Step::Next:
            CountPoint(botAI, data, row);
            // The bar is read live, whether both points are held only from the board: a visit that went on by the old
            // board would leave without the standard
            if (row.work == Objectives::Work::Plant)
            {
                data.settleMs = data.settleMs ? data.settleMs : now;
                if (getMSTimeDiff(data.settleMs, now) < SETTLE_MS)
                    return ForceToWait(LOOK_MS);
                data.settleMs = data.standardMs = 0;
            }
            data.tried |= static_cast<uint8>(1u << data.point);
            data.lostWays = 0;
            if (data.single ||
                (!StandardIsDue(botAI, data, row) &&
                 !Objectives::GoesOn(data.taken,
                                     Objectives::WantedLeft(row, Seen(botAI, row), static_cast<uint8>(bot->GetTeamId()),
                                                            Wanted(bot, data, row), data.tried))))
            {
                RpgStatus::End(botAI, StatusEnd::Outcome::Finished, {.word = verdict.word});
                return true;
            }
            data.point = Visit::NO_POINT;
            return true;
        case Objectives::Step::Go:
        {
            // A failed walk ends the status, and `data` with it: nothing is read after this
            Objectives::Point const& place = row.points[data.point];
            float const reach = Objectives::WalkReach(place, ObjectiveCatalog::RadiusOf(row.area, data.point));
            return Way(data, WorldPosition(row.map, place.FootX(), place.FootY(), place.FootZ()), reach)
                .value_or(false);
        }
        case Objectives::Step::Hold:
            return Hold(data, row, now);
    }
    return false;
}

std::optional<bool> NewRpgOutdoorPvpAction::Way(Visit& data, WorldPosition const& place, float reach)
{
    uint32 const now = Now();
    if (data.lostMs && botAI->Waits(data.lostMs, LOST_WAIT_MS, BotEvents::Due::Act))
        return true;
    data.lostMs = 0;
    ::GoTo::Answer answer = ::GoTo::Answer::Going;
    std::optional<bool> const walk = Away(place, reach, &answer, false);
    if (answer == ::GoTo::Answer::There)
        data.lostWays = 0;
    if (answer != ::GoTo::Answer::Failed)
        return walk;
    char const* const word = LostWayWord();
    StatusEnd::Outcome const outcome = word ? ::GoTo::OutcomeOf(word) : StatusEnd::Outcome::Stuck;
    if (!Objectives::SetsOutAgain(outcome, word ? word : "", data.lostWays))
    {
        RpgStatus::End(botAI, outcome, {.word = word});
        return true;
    }
    ++data.lostWays;
    data.lostMs = now;
    Note(bot, data, "refused", "way", data.lostWays);
    MoveRandomNear(LOST_STEP_YARDS);
    return true;
}

std::optional<bool> NewRpgOutdoorPvpAction::FetchQuests(Visit& data, Objectives::AreaRow const& row, uint32 now)
{
    if (!Fetches(data))
        return std::nullopt;
    auto const done = [&data]
    {
        data.gotQuests = true;
        data.setOutMs = 0;  // the way to the area's own work begins
    };
    if (!data.giverEntry)
    {
        ObjectiveQuests::Errand const errand = ObjectiveQuests::Of(botAI, row, std::nullopt);
        if (!errand.giver)
        {
            done();
            return std::nullopt;
        }
        data.giver = WorldPosition(errand.giver->mapId, errand.giver->x, errand.giver->y, errand.giver->z);
        data.giverEntry = errand.giver->entry;
        data.giverIsObject = errand.giver->isObject;
        data.setOutMs = now;
        Note(bot, data, "go", "giver", bot->GetExactDist(data.giver));
    }
    // A fight or a corpse run is no waiting; one that led away from the giver's place makes it walk there again
    data.giverMs = data.giverMs ? Objectives::Paused(data.giverMs, data.tickMs, now, GIVER_GAP_MS) : 0;
    data.tickMs = now;
    if (data.giverMs &&
        (bot->GetMapId() != data.giver.GetMapId() || bot->GetExactDist(data.giver) > GIVER_SEARCH_YARDS))
        data.giverMs = 0;
    // A failed walk ends the status, and `data` with it: nothing is read after this
    if (!data.giverMs)
    {
        if (std::optional<bool> const walk = Way(data, data.giver, GIVER_SIGHT_YARDS))
            return *walk;
        data.giverMs = data.setOutMs = now;
    }
    WorldObject* giver = nullptr;
    if (data.giverIsObject)
        giver = bot->FindNearestGameObject(data.giverEntry, GIVER_SEARCH_YARDS);
    else
        giver = bot->FindNearestCreature(data.giverEntry, GIVER_SEARCH_YARDS);
    ::GoTo::Answer const way = giver ? Approach(giver->GetGUID(), GIVER_REACH_YARDS) : ::GoTo::Answer::Failed;
    if (way == ::GoTo::Answer::Going)
        return true;
    bool const talked = way == ::GoTo::Answer::There && InteractWithNpcOrGameObjectForQuest(giver->GetGUID());
    // Away, dead or busy: it waits a while for the giver
    if (!talked && getMSTimeDiff(data.giverMs, now) < GIVER_WAIT_MS)
        return ForceToWait(urand(STAND_MIN_MS, STAND_MAX_MS));
    Note(bot, data, "quest", talked ? "asked" : "no_giver", ObjectiveQuests::Wanted(bot, row) ? 1.0f : 0.0f);
    done();
    if (ObjectiveQuests::Wanted(bot, row))
        return true;
    RpgStatus::End(botAI, StatusEnd::Outcome::Abandoned, {.word = "no_quest"});
    return true;
}

bool NewRpgOutdoorPvpAction::PartyOver(Visit& data, Objectives::AreaRow const& row, uint32 now)
{
    if (data.partyMs && getMSTimeDiff(data.partyMs, now) < LOOK_MS)
        return false;
    data.partyMs = now;
    std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(bot);
    Group const* const group = bot->GetGroup();
    Objectives::PartyFacts facts;
    facts.runs =
        purpose && purpose->asker == data.party && GroupPurposeRules::RunsObjective(purpose->kind, purpose->state);
    facts.members = group ? group->GetMembersCount() : 0;
    facts.least = GroupPurposeRules::LeastMembers(row.party);
    facts.askerHere = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(data.party)) != nullptr;
    std::optional<Objectives::Verdict> const over = Objectives::JudgeParty(facts);
    if (!over)
        return false;
    RpgStatus::End(botAI, over->outcome, {.word = over->word});
    return true;
}

void NewRpgOutdoorPvpAction::Look(Visit& data, Objectives::AreaRow const& row, uint32 now)
{
    bool const inside = Inside(bot, row, data.point, INSIDE_SHARE);
    bool const cameIn = inside && !data.inside;
    data.inside = inside;
    if (inside)
        data.setOutMs = now;
    if (data.readMs && !cameIn && getMSTimeDiff(data.readMs, now) < LOOK_MS)
        return;
    data.readMs = now;

    Objectives::AreaState const area = Seen(botAI, row);
    data.locked = area.locked;
    data.owner = area.points[data.point].owner;
    if (!inside)
        return;
    std::optional<ObjectiveBoard::Reading> const reading = ObjectiveBoard::ReadPoint(row.area, data.point);
    if (!reading)
        return;
    data.owner = reading->owner;
    uint8 const side = static_cast<uint8>(bot->GetTeamId());
    if (reading->owner != side && !data.workedMs)
        data.workedMs = now;
    if (!data.progressMs && reading->owner != side)
        Note(bot, data, "arrive", row.points[data.point].word, static_cast<float>(reading->bar));
    if (cameIn || !data.progressMs || Objectives::Progressed(data.bar, reading->bar, side))
        data.progressMs = now;
    data.bar = reading->bar;
    if (!data.arrivedMs)
        data.arrivedMs = now;
}

bool NewRpgOutdoorPvpAction::Choose(Visit& data, Objectives::AreaRow const& row, uint32 now)
{
    std::array<Objectives::PointFacts, Objectives::MAX_POINTS> facts{};
    uint8 const wanted = Wanted(bot, data, row);
    for (std::size_t at = 0; at < row.points.size() && at < facts.size(); ++at)
    {
        Objectives::Point const& place = row.points[at];
        facts[at].yards = bot->GetMapId() == row.map ? bot->GetExactDist(place.x, place.y, place.z) : 0.0f;
        facts[at].skip = (data.tried >> at) & 1u;
        facts[at].wanted = (wanted >> at) & 1u;
    }
    std::optional<std::size_t> const best =
        Objectives::ChoosePoint(row, Seen(botAI, row), static_cast<uint8>(bot->GetTeamId()), facts);
    if (!best)
        return false;
    data.point = static_cast<uint8>(*best);
    data.inside = false;
    data.setOutMs = now;
    data.workedMs = data.progressMs = data.readMs = data.spotMs = 0;
    data.owner.reset();
    Note(bot, data, "go", row.points[*best].word, facts[*best].yards);
    return true;
}

bool NewRpgOutdoorPvpAction::Hold(Visit& data, Objectives::AreaRow const& row, uint32 now)
{
    // The core counts no hidden player (Player::IsOutdoorPvPActive)
    if (bot->HasStealthAura())
        bot->RemoveAurasByType(SPELL_AURA_MOD_STEALTH);
    if (bot->HasInvisibilityAura())
        bot->RemoveAurasByType(SPELL_AURA_MOD_INVISIBILITY);
    // Down first: the core counts no flyer, and a dismount in the air is a fall
    if (GetToGround(Ground::Origin::Pick))
        return true;
    if (bot->IsMounted())
    {
        CheckMountStateAction::Dismount(bot, MountRules::How::Plain);
        return true;
    }
    if (IsWaitingForLastMove(MovementPriority::MOVEMENT_NORMAL))
        return false;
    if (!data.spotMs)
        data.spotMs = now;
    if (static_cast<int32>(now - data.spotMs) >= 0)
    {
        data.spotMs = now + urand(SPOT_MIN_MS, SPOT_MAX_MS);
        Objectives::Point const& place = row.points[data.point];
        float const radius = ObjectiveCatalog::RadiusOf(row.area, data.point);
        for (int attempt = 0; attempt < SPOT_TRIES; ++attempt)
        {
            float const angle = static_cast<float>(rand_norm()) * 2.0f * static_cast<float>(M_PI);
            float const yards = radius * frand(SPOT_MIN_SHARE, SPOT_MAX_SHARE);
            // From the bot's own height: its floor is the one it came in on
            if (OrderRoamSample(place.x + yards * std::cos(angle), place.y + yards * std::sin(angle),
                                bot->GetPositionZ(), MovementPriority::MOVEMENT_NORMAL))
                return true;
        }
    }
    return ForceToWait(urand(STAND_MIN_MS, STAND_MAX_MS));
}

bool NewRpgOutdoorPvpAction::WithUnflaggedPerson(Player* bot)
{
    Group* const group = bot->GetGroup();
    for (GroupReference* ref = group ? group->GetFirstMember() : nullptr; ref; ref = ref->next())
        if (Player* const member = ref->GetSource();
            member && IsPersonPlayer(member) && (!ReachRule::InReach(bot, member) || !member->IsPvP()))
            return true;
    return false;
}

bool NewRpgOutdoorPvpAction::Carries(Player const* bot)
{
    return std::any_of(
        Objectives::AREAS.begin(), Objectives::AREAS.end(),
        [bot](Objectives::AreaRow const& row)
        {
            return (row.load.aura && bot->HasAura(row.load.aura)) ||
                   (row.work == Objectives::Work::Plant && bot->HasAura(row.standards[bot->GetTeamId()].aura));
        });
}

void NewRpgOutdoorPvpAction::WatchCarry(PlayerbotAI* botAI, Visit& data, Objectives::AreaRow const& row, uint32 now)
{
    Player* const bot = botAI->GetBot();
    bool const carrying = bot->HasAura(row.load.aura);
    bool changed = false;
    if (!data.setOutMs || carrying != data.carrying)
    {
        changed = data.setOutMs;
        data.setOutMs = now;
        data.actedMs = 0;
        data.tries = 0;
        data.load.Clear();
        if (carrying)
        {
            Note(bot, data, "arrive", "load", data.taken);
            if (!data.arrivedMs)
                data.arrivedMs = now;
        }
        else if (data.carrying)
        {
            // A delivery clears `carrying` itself (HandIn). Its load lies where it fell, and the sources fill again
            Note(bot, data, "lost", "load", data.taken);
            data.looked = 0;
            data.source = Visit::NO_SOURCE;
        }
        data.carrying = carrying;
    }
    if (!carrying && LookForLoad(bot, data, row, now))
        changed = true;
    if (!changed)
        return;
    DropTrip(botAI, "the load changed where the visit goes");
}

bool NewRpgOutdoorPvpAction::Carry(Visit& data, Objectives::AreaRow const& row, uint32 now)
{
    WatchCarry(botAI, data, row, now);
    Objectives::CarryVerdict const verdict = Objectives::JudgeCarry(CarryFactsOf(bot, data, row, now));
    switch (verdict.step)
    {
        case Objectives::CarryStep::End:
            RpgStatus::End(botAI, verdict.outcome, {.word = verdict.word});
            return true;
        case Objectives::CarryStep::HandIn:
            return HandIn(data, row, now);
        case Objectives::CarryStep::Deliver:
        {
            // A failed walk ends the status, and `data` with it: nothing is read after this
            Objectives::Depot const& depot = row.depots[bot->GetTeamId()];
            if (std::optional<bool> const walk =
                    Way(data, WorldPosition(row.map, depot.x, depot.y, depot.z), DEPOT_REACH_YARDS))
                return *walk;
            // The trip arrives beside another bot that stands there; the trigger is smaller than that
            if (!IsWaitingForLastMove(MovementPriority::MOVEMENT_NORMAL))
                OrderRoamSample(depot.x, depot.y, depot.z, MovementPriority::MOVEMENT_NORMAL);
            return true;
        }
        case Objectives::CarryStep::Take:
            return Take(data, now);
        case Objectives::CarryStep::Seek:
            return Seek(data, row, now);
    }
    return false;
}

bool NewRpgOutdoorPvpAction::LookForLoad(Player* bot, Visit& data, Objectives::AreaRow const& row, uint32 now)
{
    // A clicked load is held until its answer (Take)
    if (data.actedMs || (data.readMs && getMSTimeDiff(data.readMs, now) < LOOK_MS))
        return false;
    data.readMs = now;
    ObjectGuid const before = data.load;
    data.load.Clear();
    if (bot->GetZoneId() != row.zone || bot->IsInFlight())
        return false;
    std::list<GameObject*> loads;
    bot->GetGameObjectListWithEntryInGrid(loads, std::vector<uint32>{row.load.source, row.load.dropped},
                                          sPlayerbotAIConfig.SightDistance);
    float nearest = std::numeric_limits<float>::max();
    for (GameObject const* load : loads)
    {
        ObjectGuid const guid = load->GetGUID();
        if (!load->isSpawned() || load->HasGameObjectFlag(GO_FLAG_IN_USE | GO_FLAG_NOT_SELECTABLE) ||
            std::find(data.passed.begin(), data.passed.end(), guid) != data.passed.end() || !bot->InSamePhase(load))
            continue;
        float const yards = guid == before ? 0.0f : bot->GetExactDist(load);
        if (yards < nearest)
        {
            nearest = yards;
            data.load = guid;
        }
    }
    if (data.load.IsEmpty() || data.load == before)
        return false;
    data.tries = 0;
    return true;
}

bool NewRpgOutdoorPvpAction::Seek(Visit& data, Objectives::AreaRow const& row, uint32 now)
{
    std::vector<Objectives::Source> const& sources = ObjectiveCatalog::SourcesOf(row.area);
    if (data.source >= sources.size())
    {
        std::optional<std::size_t> const next =
            Objectives::ChooseSource(sources, data.looked, bot->GetPositionX(), bot->GetPositionY());
        if (!next)
            return false;  // JudgeCarry ends the visit then
        data.source = static_cast<uint8>(*next);
        Objectives::Source const& place = sources[*next];
        Note(bot, data, "go", "source", bot->GetExactDist(place.x, place.y, place.z));
    }
    // A failed walk ends the status, and `data` with it
    Objectives::Source const& place = sources[data.source];
    if (std::optional<bool> const walk =
            Way(data, WorldPosition(row.map, place.x, place.y, place.z), SOURCE_REACH_YARDS))
        return *walk;
    // There, and none in sight
    if (!data.arrivedMs)
        data.arrivedMs = now;
    data.looked |= 1u << data.source;
    data.source = Visit::NO_SOURCE;
    return true;
}

bool NewRpgOutdoorPvpAction::Take(Visit& data, uint32 now)
{
    auto const passOver = [&data]
    {
        data.passed[data.passedNext] = data.load;
        data.passedNext = static_cast<uint8>((data.passedNext + 1) % data.passed.size());
        data.load.Clear();
        return true;
    };
    // The click's answer is the aura, seen by the next tick; the cast may be broken by a hit, so it tries again
    if (data.actedMs)
    {
        if (bot->IsNonMeleeSpellCast(false, false, true) ||
            botAI->Waits(data.actedMs, ACT_AGAIN_MS, BotEvents::Due::Act))
            return true;
        data.actedMs = 0;
        data.triedMs = now;
        return ++data.tries < TAKE_TRIES || passOver();
    }
    switch (Approach(data.load, LOAD_REACH_YARDS))
    {
        case ::GoTo::Answer::Going:
            return true;
        case ::GoTo::Answer::Failed:
            return passOver();
        case ::GoTo::Answer::There:
            break;
    }
    if (GetsReady())
        return true;
    GameObject* const load = botAI->GetGameObject(data.load);
    SpellInfo const* const opening = load ? sSpellMgr->GetSpellInfo(OpeningSpell(bot, load)) : nullptr;
    if (!opening)
        return passOver();
    data.actedMs = now;
    // A click opens an object without a lock at once. No flight starts for a bot in combat, but its bombs would be
    // given
    if (!load->GetGOInfo()->GetLockId())
    {
        if (bot->IsInCombat())
        {
            data.actedMs = 0;
            return ForceToWait(LOOK_MS);
        }
        load->Use(bot);
        return true;
    }
    // The spell deletes itself. The object has a lock, so the core takes no plain use of it (CanBeUsedDirectlyBy)
    Spell* const spell = new Spell(bot, opening, TRIGGERED_NONE);
    spell->m_targets.SetGOTarget(load);
    if (SpellCastResult const result = spell->prepare(&spell->m_targets); result != SPELL_CAST_OK)
        Note(bot, data, "refused", "load", static_cast<float>(result));
    return true;
}

bool NewRpgOutdoorPvpAction::GetsReady()
{
    if (GetToGround(Ground::Origin::Pick))
        return true;
    if (bot->IsMounted())
    {
        CheckMountStateAction::Dismount(bot, MountRules::How::Plain);
        return true;
    }
    if (NewRpgHelpers::RealShapeshift(bot))
    {
        bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
        return true;
    }
    if (bot->isMoving())
        BotMotion::Stop(botAI, *bot);
    return false;
}

Objectives::StandardVerdict NewRpgOutdoorPvpAction::WatchStandard(PlayerbotAI* botAI, Visit& data,
                                                                  Objectives::AreaRow const& row, uint32 now)
{
    if (row.work != Objectives::Work::Plant)
        return {};
    Player* const bot = botAI->GetBot();
    uint8 const side = static_cast<uint8>(bot->GetTeamId());
    bool const carrying = bot->HasAura(row.standards[side].aura);
    // Planted or lost: the board says which, a moment later
    if (data.carrying && !carrying && Seen(botAI, row).graveyard != side)
    {
        data.settleMs = data.settleMs ? data.settleMs : now;
        if (getMSTimeDiff(data.settleMs, now) < SETTLE_MS)
            return {Objectives::StandardStep::Plant, StatusEnd::Outcome::Finished, "plant"};
    }
    bool const changed = carrying != data.carrying;
    if (changed || !data.standardMs || getMSTimeDiff(data.standardMs, now) >= LOOK_MS)
    {
        data.standardMs = now;
        data.standardDue = StandardIsDue(botAI, data, row);
    }
    if (changed)
    {
        data.carrying = carrying;
        data.load.Clear();
        data.actedMs = data.settleMs = 0;
        data.tries = 0;
        if (carrying)
        {
            Note(bot, data, "arrive", "standard", data.taken);
            if (!data.arrivedMs)
                data.arrivedMs = now;
        }
        else if (Seen(botAI, row).graveyard == side)
        {
            ++data.taken;
            ++botAI->objectiveMemory.results;
            Note(bot, data, "taken", "standard", data.taken);
        }
        else
            Note(bot, data, "lost", "standard", data.taken);
    }
    Objectives::StandardFacts facts;
    facts.carrying = carrying;
    facts.due = data.standardDue;
    facts.refused = data.noStandard;
    facts.switchedOff = !IsOn(row.area);
    facts.grouped = WithUnflaggedPerson(bot);
    facts.deaths = data.deaths;
    facts.stepMs = data.standard ? Since(data.setOutMs, now) : 0;
    facts.visitMs = Since(data.arrivedMs, now);
    facts.stayMs = data.stayMs;
    facts.wayMs = data.wayMs;
    Objectives::StandardVerdict const verdict = Objectives::JudgeStandard(facts);
    if (static_cast<uint8>(verdict.step) != data.standard)
    {
        // Due means that both points are held: the board may say so before the visit has read the bar of its own
        if (verdict.step == Objectives::StandardStep::Fetch)
            CountPoint(botAI, data, row);
        data.standard = static_cast<uint8>(verdict.step);
        data.setOutMs = now;
        data.giverMs = 0;
        data.point = Visit::NO_POINT;
        data.inside = false;
        DropTrip(botAI, "the standard changed where the visit goes");
    }
    return verdict;
}

std::optional<bool> NewRpgOutdoorPvpAction::PlantStandard(Visit& data, Objectives::AreaRow const& row, uint32 now)
{
    Objectives::StandardVerdict const verdict = WatchStandard(botAI, data, row, now);
    switch (verdict.step)
    {
        case Objectives::StandardStep::None:
            return std::nullopt;
        case Objectives::StandardStep::End:
            RpgStatus::End(botAI, verdict.outcome, {.word = verdict.word});
            return true;
        case Objectives::StandardStep::Fetch:
            return AskForStandard(data, row, now);
        case Objectives::StandardStep::Plant:
            break;
    }
    if (!bot->HasAura(row.standards[bot->GetTeamId()].aura))
        return ForceToWait(LOOK_MS);
    // A failed walk ends the status, and `data` with it
    if (std::optional<bool> const walk =
            Way(data, WorldPosition(row.map, row.graveyard.x, row.graveyard.y, row.graveyard.z), GIVER_SIGHT_YARDS))
        return *walk;
    if (data.load.IsEmpty())
    {
        std::list<GameObject*> banners;
        bot->GetGameObjectListWithEntryInGrid(
            banners, std::vector<uint32>(row.graveyard.banners.begin(), row.graveyard.banners.end()),
            GIVER_SEARCH_YARDS);
        auto const banner =
            std::find_if(banners.begin(), banners.end(), [](GameObject* object) { return object->isSpawned(); });
        if (banner == banners.end() ||
            std::find(data.passed.begin(), data.passed.end(), (*banner)->GetGUID()) != data.passed.end())
        {
            RpgStatus::End(botAI, StatusEnd::Outcome::Stuck, {.word = "no_banner"});
            return true;
        }
        data.load = (*banner)->GetGUID();
    }
    return Take(data, now);
}

bool NewRpgOutdoorPvpAction::AskForStandard(Visit& data, Objectives::AreaRow const& row, uint32 now)
{
    Objectives::Standard const& own = row.standards[bot->GetTeamId()];
    // A failed walk ends the status, and `data` with it
    if (std::optional<bool> const walk = Way(data, WorldPosition(row.map, own.x, own.y, own.z), GIVER_SIGHT_YARDS))
        return *walk;
    if (!data.giverMs)
        data.giverMs = now;
    auto const without = [&](char const* why)
    {
        Note(bot, data, "refused", why, data.tries);
        data.noStandard = true;
        return true;
    };
    Creature* const scout = bot->FindNearestCreature(own.scout, GIVER_SEARCH_YARDS);
    ::GoTo::Answer const way = scout ? Approach(scout->GetGUID(), GIVER_REACH_YARDS) : ::GoTo::Answer::Failed;
    if (way == ::GoTo::Answer::Going)
        return true;
    if (way == ::GoTo::Answer::Failed)
        return getMSTimeDiff(data.giverMs, now) < GIVER_WAIT_MS ? ForceToWait(urand(STAND_MIN_MS, STAND_MAX_MS))
                                                                : without("no_scout");
    if (GetsReady())
        return true;
    if (data.actedMs && getMSTimeDiff(data.actedMs, now) < ACT_AGAIN_MS)
        return true;
    if (data.tries >= TAKE_TRIES)
        return without("standard");
    data.actedMs = now;
    ++data.tries;
    // As a client asks: the scout shows the option only while the standard can be had (OutdoorPvP::CanTalkTo)
    WorldPacket hello(CMSG_GOSSIP_HELLO, 8);
    hello << scout->GetGUID();
    bot->GetSession()->HandleGossipHelloOpcode(hello);
    GossipMenu const& menu = bot->PlayerTalkClass->GetGossipMenu();
    for (auto const& [option, item] : menu.GetMenuItems())
        if (item.OptionType == GOSSIP_OPTION_OUTDOORPVP)
        {
            WorldPacket select(CMSG_GOSSIP_SELECT_OPTION, 8 + 4 + 4);
            select << scout->GetGUID() << static_cast<uint32>(menu.GetMenuId()) << static_cast<uint32>(option);
            bot->GetSession()->HandleGossipSelectOptionOpcode(select);
            return true;
        }
    bot->PlayerTalkClass->SendCloseGossip();
    return without("standard");
}

Objectives::TownVerdict NewRpgOutdoorPvpAction::WatchTown(PlayerbotAI* botAI, Visit& data,
                                                          Objectives::AreaRow const& row, uint32 now)
{
    using Objectives::TownStep;
    if (row.work != Objectives::Work::Town)
        return {};
    Player* const bot = botAI->GetBot();
    Objectives::TownFacts facts;
    facts.side = static_cast<uint8>(bot->GetTeamId());
    facts.state = Seen(botAI, row);
    // What the last click did, by the zone's signs. They may change just after Take has given it up; later than that
    // somebody else did it
    bool const clicked = data.actedMs || (data.triedMs && getMSTimeDiff(data.triedMs, now) < ACT_AGAIN_MS);
    if (data.site < facts.state.roosts.size() && clicked)
    {
        Objectives::Roost const sign = facts.state.roosts[data.site];
        TownStep const step = static_cast<TownStep>(data.town);
        bool const did = Objectives::ClickDidIt(step, sign, facts.side);
        if (did && step == TownStep::Build)
            Note(bot, data, "built", "roost", data.site);
        else if (did)
        {
            ++data.taken;
            ++botAI->objectiveMemory.results;
            Note(bot, data, "taken", "roost", data.taken);
        }
    }
    uint32 const guards = facts.state.guardsLeft.value_or(0);
    if (data.guardMs && guards < data.guards)
    {
        data.guardMs = now;
        Note(bot, data, "fell", "guard", guards);
    }
    data.guards = guards;
    facts.x = bot->GetPositionX();
    facts.y = bot->GetPositionY();
    if (data.site != Visit::NO_POINT)
        facts.site = data.site;
    facts.tried = data.sitesTried;
    facts.inFlight = bot->IsInFlight();
    facts.switchedOff = !IsOn(row.area);
    facts.grouped = WithUnflaggedPerson(bot);
    facts.deaths = data.deaths;
    facts.stepMs = data.town ? Since(data.setOutMs, now) : 0;
    facts.stillMs = Since(data.guardMs, now);
    facts.visitMs = Since(data.arrivedMs, now);
    facts.stayMs = data.stayMs;
    facts.wayMs = data.wayMs;
    Objectives::TownVerdict const verdict = Objectives::JudgeTown(row, facts);
    bool const goes = verdict.step == TownStep::Near || verdict.step == TownStep::Fly ||
                      verdict.step == TownStep::Build || verdict.step == TownStep::Burn;
    uint8 const site = goes ? static_cast<uint8>(verdict.site) : Visit::NO_POINT;
    if (static_cast<uint8>(verdict.step) != data.town || site != data.site)
    {
        bool const moved = site != data.site;
        if (verdict.step == TownStep::None)
            data.guardMs = 0;
        data.town = static_cast<uint8>(verdict.step);
        data.site = site;
        data.siteMs = 0;
        data.setOutMs = now;
        data.load.Clear();
        data.passed = {};
        data.actedMs = data.triedMs = data.settleMs = 0;
        data.tries = 0;
        data.point = Visit::NO_POINT;
        data.inside = false;
        if (verdict.step != TownStep::None && verdict.step != TownStep::End)
            Note(bot, data, "go", verdict.word, site);
        if (moved)
            DropTrip(botAI, "the town changed where the visit goes");
    }
    return verdict;
}

std::optional<bool> NewRpgOutdoorPvpAction::WorkTown(Visit& data, Objectives::AreaRow const& row, uint32 now)
{
    using Objectives::TownStep;
    Objectives::TownVerdict const verdict = WatchTown(botAI, data, row, now);
    if (verdict.step == TownStep::None)
        return std::nullopt;
    if (verdict.step == TownStep::End)
    {
        RpgStatus::End(botAI, verdict.outcome, {.word = verdict.word});
        return true;
    }
    if (verdict.step == TownStep::Ride)
        return ThrowBomb(data, row, now);
    Objectives::RoostSite const& site = row.garrison.sites[verdict.site];
    // A failed walk ends the status, and `data` with it
    if (std::optional<bool> const walk = Way(data, WorldPosition(row.map, site.x, site.y, site.z), SITE_REACH_YARDS))
        return *walk;
    // The last tick at the roost: a fight, a corpse run or a walk back since then does not count as time there
    uint32 const atSiteMs = std::exchange(data.tickMs, now);
    if (!data.arrivedMs)
        data.arrivedMs = now;
    if (!data.guardMs)
        data.guardMs = now;
    data.setOutMs = now;
    if (verdict.step == TownStep::Near)
        return ForceToWait(LOOK_MS);
    // A roost that keeps the bot without a flight is given up
    data.siteMs = data.siteMs ? Objectives::Paused(data.siteMs, atSiteMs, now) : now;
    if (getMSTimeDiff(data.siteMs, now) >= AT_SITE_MS)
    {
        data.sitesTried |= static_cast<uint8>(1u << verdict.site);
        Note(bot, data, "refused", "roost", static_cast<float>(verdict.site));
        return true;
    }
    if (data.load.IsEmpty())
    {
        uint8 const side = static_cast<uint8>(bot->GetTeamId());
        std::list<GameObject*> objects;
        bot->GetGameObjectListWithEntryInGrid(objects,
                                              verdict.step == TownStep::Fly     ? site.roost[side]
                                              : verdict.step == TownStep::Build ? site.destroyed[side]
                                                                                : site.wagon[1 - side],
                                              SITE_SEARCH_YARDS);
        auto const usable = [&data](GameObject* found)
        {
            return found->isSpawned() &&
                   std::find(data.passed.begin(), data.passed.end(), found->GetGUID()) == data.passed.end();
        };
        auto const object = std::find_if(objects.begin(), objects.end(), usable);
        if (object == objects.end())
        {
            // The signs and the objects may be a moment apart
            data.settleMs = data.settleMs ? data.settleMs : now;
            if (getMSTimeDiff(data.settleMs, now) < SETTLE_MS)
                return ForceToWait(LOOK_MS);
            data.sitesTried |= static_cast<uint8>(1u << verdict.site);
            Note(bot, data, "refused", "roost", static_cast<float>(verdict.site));
            return true;
        }
        data.load = (*object)->GetGUID();
        data.settleMs = 0;
    }
    return Take(data, now);
}

bool NewRpgOutdoorPvpAction::ThrowBomb(Visit& data, Objectives::AreaRow const& row, uint32 now)
{
    Item* const bomb = bot->GetItemByEntry(row.garrison.bomb);
    if (!bomb || bot->GetAreaId() != row.garrison.area)
        return ForceToWait(LOOK_MS);
    // The last one is not off its hand yet
    if (bot->IsNonMeleeSpellCast(false, false, true))
        return ForceToWait(BOMB_MS / 2);
    // The bombs have a cooldown (2 s); a try within it is refused and costs the tick
    if (uint32 const left =
            bot->GetSpellHistory()->GetRemainingCooldown(static_cast<uint32>(bomb->GetTemplate()->Spells[0].SpellId)))
        return ForceToWait(std::min(left, 2 * BOMB_MS));
    std::list<Creature*> guards;
    bot->GetCreatureListWithEntryInGrid(guards, row.garrison.guards[1 - bot->GetTeamId()],
                                        Objectives::TownTuning().reachYards);
    std::vector<Creature*> alive;
    std::vector<Objectives::GuardFacts> facts;
    for (Creature* const guard : guards)
    {
        if (!guard->IsAlive())
            continue;
        auto const burns = [&](auto const& thrown)
        { return thrown.first == guard->GetGUID() && getMSTimeDiff(thrown.second, now) < BURN_MS; };
        alive.push_back(guard);
        facts.push_back({guard->GetPositionX(), guard->GetPositionY(), bot->GetExactDist(guard),
                         guard->GetHealthPct() / 100.0f, std::ranges::any_of(data.bombed, burns)});
    }
    std::optional<std::size_t> const best = Objectives::ChooseGuard(facts);
    if (!best)
        return ForceToWait(BOMB_MS);
    Creature* const target = alive[*best];
    ItemUse::PacketFields fields;
    fields.bag = bomb->GetBagSlot();
    fields.slot = bomb->GetSlot();
    fields.spellId = static_cast<uint32>(bomb->GetTemplate()->Spells[0].SpellId);
    fields.itemGuid = bomb->GetGUID().GetRawValue();
    fields.targetMask = TARGET_FLAG_DEST_LOCATION;
    fields.x = target->GetPositionX();
    fields.y = target->GetPositionY();
    fields.z = target->GetPositionZ();
    std::vector<std::uint8_t> const bytes = ItemUse::UsePacketBytes(fields);
    WorldPacket packet(CMSG_USE_ITEM, bytes.size());
    packet.append(bytes.data(), bytes.size());
    uint32 const before = bot->GetItemCount(row.garrison.bomb);
    // The use may take the last bomb with it: `bomb` is not read after it
    bot->GetSession()->HandleUseItemOpcode(packet);
    bool const thrown = bot->GetItemCount(row.garrison.bomb) < before;
    if (thrown)
    {
        data.bombed[data.bombedNext] = {target->GetGUID(), now};
        data.bombedNext = static_cast<uint8>((data.bombedNext + 1) % data.bombed.size());
    }
    Note(bot, data, thrown ? "bomb" : "refused", "guard", facts[*best].health);
    return ForceToWait(BOMB_MS);
}

bool NewRpgOutdoorPvpAction::HandIn(Visit& data, Objectives::AreaRow const& row, uint32 now)
{
    if (data.actedMs && getMSTimeDiff(data.actedMs, now) < ACT_AGAIN_MS)
        return true;
    data.actedMs = now;
    WorldPacket packet(CMSG_AREATRIGGER, 4);
    packet << row.depots[bot->GetTeamId()].trigger;
    bot->GetSession()->HandleAreaTriggerOpcode(packet);
    if (bot->HasAura(row.load.aura))
        return true;
    data.actedMs = 0;
    data.carrying = false;
    data.setOutMs = now;
    ++data.taken;
    ++botAI->objectiveMemory.results;
    // The sources fill again on their own: every one is worth a look
    data.looked = 0;
    data.source = Visit::NO_SOURCE;
    data.passed = {};
    Note(bot, data, "taken", "load", data.taken);
    return true;
}

bool NewRpgOutdoorPvpAction::EndOverdue(PlayerbotAI* botAI)
{
    Visit* const data = VisitOf(botAI);
    if (!data || data->area >= Objectives::Area::Count)
        return false;
    Attend(botAI, *data);
    if (Objectives::AreaRow const& row = Objectives::RowOf(data->area);
        row.work == Objectives::Work::Carry && !Fetches(*data))
    {
        WatchCarry(botAI, *data, row, Now());
        // Where the next load is, is the visit's own ticks'
        Objectives::CarryFacts carry = CarryFactsOf(botAI->GetBot(), *data, row, Now());
        carry.loadInSight = true;
        Objectives::CarryVerdict const verdict = Objectives::JudgeCarry(carry);
        if (verdict.step != Objectives::CarryStep::End)
            return false;
        RpgStatus::End(botAI, verdict.outcome, {.word = verdict.word});
        return true;
    }
    if (!Fetches(*data))
    {
        Objectives::StandardVerdict const standard = WatchStandard(botAI, *data, Objectives::RowOf(data->area), Now());
        if (standard.step == Objectives::StandardStep::End)
        {
            RpgStatus::End(botAI, standard.outcome, {.word = standard.word});
            return true;
        }
        if (standard.step != Objectives::StandardStep::None)
            return false;
        Objectives::TownVerdict const town = WatchTown(botAI, *data, Objectives::RowOf(data->area), Now());
        if (town.step == Objectives::TownStep::End)
        {
            RpgStatus::End(botAI, town.outcome, {.word = town.word});
            return true;
        }
        if (town.step != Objectives::TownStep::None)
            return false;
    }
    // Under way the walk's ticks run, not the visit's: a point a friend took meanwhile, or whose radius the bot stands
    // in already (its foot may be held by the owner's guards), needs no walk to its foot
    if (!Fetches(*data) && data->point != Visit::NO_POINT && botAI->GetTravel().Trip())
    {
        Player* const bot = botAI->GetBot();
        Objectives::AreaRow const& row = Objectives::RowOf(data->area);
        std::optional<uint8> const owner = Seen(botAI, row).points[data->point].owner;
        if (owner && *owner == static_cast<uint8>(bot->GetTeamId()))
            DropTrip(botAI, "the point is its side's already");
        else if (Inside(bot, row, data->point, INSIDE_SHARE))
            DropTrip(botAI, "it stands in the point's radius");
    }
    // The point's result and the bar's rest are the visit's own ticks'
    Objectives::RunFacts facts = FactsOf(botAI->GetBot(), *data, Now());
    facts.owner.reset();
    facts.locked = false;
    facts.stillMs = 0;
    Objectives::Verdict const verdict = Objectives::Judge(facts);
    if (verdict.step != Objectives::Step::End)
        return false;
    RpgStatus::End(botAI, verdict.outcome, {.word = verdict.word});
    return true;
}

void NewRpgOutdoorPvpAction::EndVisit(PlayerbotAI* botAI, Visit const& data, StatusEnd::Outcome outcome,
                                      char const* word)
{
    WorldPvp::Drop(botAI, WorldPvp::FlagReason::Objective);
    WorldPvp::NoteObjective(botAI, false);
    if (data.area >= Objectives::Area::Count)
        return;
    std::string_view const end = word ? word : StatusEnd::Word(outcome);
    Note(botAI->GetBot(), data, "end", end, data.taken);
    // With no visit left to bring it home the load goes back to the ground, as a player would drop it: it would keep
    // the bot off every mount and flight
    if (Objectives::AreaRow const& row = Objectives::RowOf(data.area); row.load.aura)
        botAI->GetBot()->RemoveAurasDueToSpell(row.load.aura);
    else if (row.work == Objectives::Work::Plant)
        botAI->GetBot()->RemoveAurasDueToSpell(row.standards[botAI->GetBot()->GetTeamId()].aura);
    if (!StatusEnd::Judged(outcome))
        return;
    // The asker's end is the party's, and so is whoever sees first that it fell apart: the purpose ends, and with it
    // the other members' visits
    Player* const bot = botAI->GetBot();
    if (Group const* const group = data.party ? bot->GetGroup() : nullptr;
        group && (data.party == bot->GetGUID().GetCounter() || end == std::string_view(Objectives::PARTY_BROKEN)))
        GroupPurposeMgr::Instance().QueueRunEnd(group->GetGUID().GetCounter(), outcome == StatusEnd::Outcome::Finished);
    Objectives::AreaMemory& memory = botAI->objectiveMemory.Of(data.area);
    memory.leftMs = Now();
    if (Objectives::Failed(outcome, end))
        memory.failedMs = memory.leftMs;
}

void NewRpgOutdoorPvpAction::OnDeath(Player* player)
{
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(player);
    Visit* const data = botAI ? VisitOf(botAI) : nullptr;
    if (!data)
        return;
    // A click the death broke off: what changes there from now on is somebody else's doing
    data->actedMs = data->triedMs = 0;
    if (!data->arrivedMs || data->deaths == std::numeric_limits<uint8>::max())
        return;
    // A carrier's place is its whole zone: it can be met anywhere on its way
    Objectives::AreaRow const& row = Objectives::RowOf(data->area);
    if (row.work == Objectives::Work::Carry || data->standard || data->town
            ? player->GetZoneId() == row.zone
            : Inside(player, row, data->point, DEATH_SHARE))
        ++data->deaths;
}

bool NewRpgOutdoorPvpAction::KeepsOnFoot(PlayerbotAI* botAI)
{
    Visit const* const data = VisitOf(botAI);
    if (!data || data->area >= Objectives::Area::Count)
        return false;
    Player* const bot = botAI->GetBot();
    Objectives::AreaRow const& row = Objectives::RowOf(data->area);
    // At a giver and at what it opens the bot is on foot: mounting again each time it got off, it would never come to
    // ask or to open. Only there: after a death the way back is ridden
    if (data->giverMs && Fetches(*data))
    {
        if (bot->GetMapId() == data->giver.GetMapId() && bot->GetExactDist(data->giver) <= GIVER_SEARCH_YARDS)
            return true;
    }
    else if (data->giverMs && data->standard == static_cast<uint8>(Objectives::StandardStep::Fetch))
    {
        Objectives::Standard const& own = row.standards[bot->GetTeamId()];
        if (bot->GetMapId() == row.map && bot->GetExactDist(own.x, own.y, own.z) <= GIVER_SEARCH_YARDS)
            return true;
    }
    GameObject* const load = data->load ? botAI->GetGameObject(data->load) : nullptr;
    return (load && bot->GetExactDist(load) <= SITE_SEARCH_YARDS) || Inside(bot, row, data->point, INSIDE_SHARE);
}
