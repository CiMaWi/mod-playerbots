/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PullAsk.h"

#include <algorithm>
#include <cmath>
#include <span>

#include "AmmoFit.h"
#include "Awareness.h"
#include "AwarenessInternal.h"
#include "CharmInfo.h"
#include "CombatTarget.h"
#include "Creature.h"
#include "GameTime.h"
#include "Item.h"
#include "ItemTemplate.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "PullPetRules.h"
#include "SteeringStore.h"
#include "Timer.h"
#include "WalkWay.h"
#include "WayCircleRules.h"
#include "WorldLog.h"

namespace Steering
{
namespace
{
using AwarenessRules::Picture;
using AwarenessRules::Seen;
using PullBudgetRules::Said;
using PullRules::NoPull;
using WayRoundRules::Spot;

// A weapon's shot has a least range
constexpr float SHOT_LEAST_YARDS = 8.0f;
constexpr std::uint32_t SHOT_FLIES_MS = 2000;  // until the shot has hit

constexpr std::uint32_t SPELL_SHOOT = 3018;
constexpr std::uint32_t SPELL_THROW = 2764;

// Stands still within one update of the bot
std::uint32_t Now() { return static_cast<std::uint32_t>(GameTime::GetGameTimeMS().count()); }

// A bot that could begin a pull now
bool MayPull(PlayerbotAI* botAI, Player* bot)
{
    return bot && bot->IsInWorld() && bot->IsAlive() && !bot->IsInCombat() && !bot->IsInFlight() &&
           !bot->GetTransport() && !bot->GetVehicle() && !Awareness::Fleeing(botAI);
}

// The shot of the ranged weapon that a bot wears, 0: none, or it cannot fire it
std::uint32_t WeaponShot(Player const* bot)
{
    Item const* const weapon = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_RANGED);
    ItemTemplate const* const made = weapon && !weapon->IsBroken() ? weapon->GetTemplate() : nullptr;
    if (!made || made->Class != ITEM_CLASS_WEAPON || made->SubClass == ITEM_SUBCLASS_WEAPON_WAND ||
        !AmmoFit::Selected(bot, made))
        return 0;
    std::uint32_t const spell = made->SubClass == ITEM_SUBCLASS_WEAPON_THROWN ? SPELL_THROW : SPELL_SHOOT;
    return bot->HasSpell(spell) ? spell : 0;
}

// What PullRules::Find asks for
struct PullAsks
{
    Player* bot;
    Picture const& picture;
    Creature const* target;
    WayRoundRules::Floor* floor;
    bool hidden;

    WayRoundRules::Answer Way(WayRoundRules::Input const& in) const
    {
        WayRoundRules::Walk walk;
        auto const ground = [this](Spot const& a, Spot const& b) { return Ground(a, b); };
        return WayRoundRules::Ask(in, *floor, walk, SearchScratch(), ground);
    }

    float Ground(Spot const& a, Spot const& b) const { return WayGround(bot, a, b); }

    bool Sees(Spot const& a, Spot const& b) const { return InSight(a, b, VMAP::ModelIgnoreFlags::Nothing); }
    // As the engine asks for a spell
    bool Casts(Spot const& a, Spot const& b) const { return InSight(a, b, VMAP::ModelIgnoreFlags::M2); }

    bool InSight(Spot const& a, Spot const& b, VMAP::ModelIgnoreFlags ignored) const
    {
        float const eyes = bot->GetCollisionHeight();
        return bot->GetMap()->isInLineOfSight(a.x, a.y, a.z + eyes, b.x, b.y, b.z + eyes, bot->GetPhaseMask(),
                                              LINEOFSIGHT_ALL_CHECKS, ignored);
    }

    bool Answers(std::int16_t slot) const
    {
        Creature const* const callee =
            ObjectAccessor::GetCreature(*bot, ObjectGuid(picture.units[static_cast<std::size_t>(slot)].guid));
        return callee && Awareness::AnswersUnsighted(target, callee, bot, hidden);
    }
};

PullRules::Input InputOf(PlayerbotAI* botAI, Player* bot, Picture const& picture, std::int16_t slot,
                         Creature const* target)
{
    PullRules::Input in;
    in.picture = &picture;
    in.target = slot;
    Position const leash = Awareness::LeashPoint(target);
    in.leash = {leash.GetPositionX(), leash.GetPositionY(), leash.GetPositionZ()};
    in.way.bot = {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    in.way.speed = std::max(bot->GetSpeed(MOVE_RUN), 1.0f);
    in.callRadius = Awareness::AssistRadius();
    in.careful = Awareness::CareStretch(botAI);
    in.closes = !AwarenessRules::OpensFromRange(picture.self.role);
    bool const weapon = in.closes && WeaponShot(bot);
    if (!in.closes || weapon)
    {
        // A hunter's too: the fight's reach of every role from range. GetRange("shoot") is no weapon's range (5 yd)
        in.shotYards = botAI->GetRange("spell");
        in.shotLeastYards = weapon || bot->getClass() == CLASS_HUNTER ? SHOT_LEAST_YARDS : 0.0f;
    }
    return in;
}

// A pet that goes at what the bot attacks (PetRules::Orders)
bool PetGoes(Player const* bot)
{
    Guardian const* const pet = bot->GetGuardianPet();
    if (!pet || !pet->IsAlive() || pet->HasReactState(REACT_PASSIVE))
        return false;
    CharmInfo const* const charmInfo = const_cast<Guardian*>(pet)->GetCharmInfo();
    return charmInfo && !charmInfo->HasCommandState(COMMAND_STAY);
}

// Whether the creature leaves its group for the bot
bool ComesOut(Creature const* target, Seen const& seen, PullRules::Plan const& plan)
{
    return PullPetRules::Comes(seen.casts, plan.corner,
                               target->HasUnitState(UNIT_STATE_ROOT) || target->HasUnitFlag(UNIT_FLAG_DISABLE_MOVE));
}

void AddJoins(AwarenessRules::UnitList& joins, AwarenessRules::UnitList const& more)
{
    joins.formation |= more.formation;
    for (std::uint8_t i = 0; i < more.size && joins.size < AwarenessRules::PICTURE_SIZE; ++i)
        if (std::find(joins.refs.begin(), joins.refs.begin() + joins.size, more.refs[i]) ==
            joins.refs.begin() + joins.size)
            joins.refs[joins.size++] = more.refs[i];
}

// Whoever joins the target's fight by its call or its formation while the bot draws it off: asked where the target
// stands, with the bot where it opens, and where it is fought. PullRules asked the line between. A target that does not
// come out is fought by the bot's pet where it stands: whoever notices the pet there joins too (AY7)
AwarenessRules::UnitList PullJoiners(Player* bot, Picture const& picture, std::int16_t slot,
                                     PullRules::Plan const& plan)
{
    Picture there = picture;
    there.self.x = plan.open.x;
    there.self.y = plan.open.y;
    there.self.z = plan.open.z;
    AwarenessRules::UnitList joins = Awareness::JoinersIn(bot, there, slot, AwarenessRules::CallReach::Chain);
    Seen& target = there.units[static_cast<std::size_t>(slot)];
    there.self.x = target.x = plan.stand.x;
    there.self.y = target.y = plan.stand.y;
    there.self.z = target.z = plan.stand.z;
    AddJoins(joins, Awareness::JoinersIn(bot, there, slot, AwarenessRules::CallReach::Chain));
    Seen const& seen = picture.units[static_cast<std::size_t>(slot)];
    Creature const* const creature = ObjectAccessor::GetCreature(*bot, ObjectGuid(seen.guid));
    if (creature && PetGoes(bot) && !ComesOut(creature, seen, plan))
        AddJoins(joins, PullPetRules::Noticing(
                            picture, slot,
                            PullPetRules::WayAt({plan.open.x, plan.open.y, plan.open.z}, {seen.x, seen.y, seen.z})));
    return joins;
}

// The fight judged at the plan's places
AwarenessRules::TargetAnswer JudgedThere(Player* bot, PullRules::Input const& in, PullRules::Plan const& plan)
{
    std::array<AwarenessRules::Approach, WayRoundRules::WAY_MAX + 1> pieces;
    std::size_t const count = PullRules::PiecesOf(plan, in.way.speed, pieces);
    return AwarenessRules::JudgeTarget(*in.picture, AwarenessRules::THE_BOT, in.target,
                                       PullJoiners(bot, *in.picture, in.target, plan), in.careful, 0,
                                       {pieces.data(), count});
}

// The circles of the walk's question at the bot's place, the creatures the walk does not know as unseen
void CirclesFor(PlayerbotAI* botAI, Player* bot, Store const& store, WayStore& around, WayRoundRules::Input& in)
{
    in.goal = in.bot;
    ReadCircles(botAI, bot, store, {}, around, in, getMSTime());
    in.circles = around.circles.data();
    in.circleCount = around.circleCount;
    in.players = around.players;
    std::span<std::uint64_t const> known;
    if (store.way)
        known = std::span(store.way->state.known).first(store.way->state.knownCount);
    for (std::size_t c = 0; c < around.circleCount; ++c)
        if (((around.hidden & ~around.players) >> c & 1u) && !std::ranges::count(known, around.circles[c].id))
            around.circles[c].entry = WayRoundRules::Entry::Unseen;
}

// How a plan that took more than one call ended: seconds the bot stood for it, the calls, and the yards it went
void AnsweredRow(Player* bot, PullStore const& pull, std::uint64_t target, NoPull why, std::uint32_t now)
{
    PullBudgetRules::Budget const& budget = pull.budget;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Target, "pull_asked", PullRules::Word(why),
                       static_cast<float>(now - budget.openMs) / 1000.0f,
                       {{"calls", static_cast<float>(budget.openCalls)},
                        {"yards", bot->GetExactDist2d(pull.begunAt.x, pull.begunAt.y)}},
                       ObjectGuid(target).GetEntry());
}

// One call about this creature: PullRules::Find once. spentSeconds: of the pull that is carried out, without its
// waits
PullRules::Plan Call(PlayerbotAI* botAI, Player* bot, Store& store, std::uint64_t target, float spentSeconds = 0.0f,
                     bool missed = false)
{
    static PerformanceData* const row = sPerfMonitor.acquire(PERF_MON_VALUE, "awareness pull");
    PerfMonitorScope const scope(PerfMonitor::IsEnabled() ? row : nullptr);
    std::uint32_t const now = Now();
    WayStore around;
    WayRoundRules::Input way;
    way.bot = {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    CirclesFor(botAI, bot, store, around, way);
    // The circles may have made the picture anew
    Picture const& picture = Awareness::Look(botAI);
    std::int16_t const slot = AwarenessRules::SlotOf(picture, target);
    Creature const* const creature = ObjectAccessor::GetCreature(*bot, ObjectGuid(target));
    PullStore& pull = *store.pull;
    if (slot < 0 || !creature)
    {
        if (pull.budget.openId == target)
            PullBudgetRules::Drop(pull.budget);
        PullRules::Plan later;
        later.why = NoPull::NotYet;
        return later;
    }
    Seen const& seen = picture.units[slot];
    if (pull.budget.openId != target)
        pull.begunAt = way.bot;
    PullRules::Tried& tried = PullBudgetRules::Call(pull.budget, target, {seen.x, seen.y, seen.z}, now);
    if (store.way && store.way->floor)
        pull.floor = store.way->floor;
    // A dry walk's kept answers are not the pull's: wet ground is ground to it
    if (pull.floor && pull.floor->dry)
        pull.floor.reset();
    FloorAt(bot, way.bot, pull.floor);

    PullRules::Input in = InputOf(botAI, bot, picture, slot, creature);
    in.way.circles = way.circles;
    in.way.circleCount = way.circleCount;
    in.way.players = way.players;
    in.floor = pull.floor.get();
    in.spentSeconds = spentSeconds;
    // The present plan's place drew nothing: the next one is nearer
    if (missed && pull.act.plan.shoots && in.shotYards > 0.0f)
        in.shotYards = PullActRules::NearerShot(in.shotYards, std::max(in.shotLeastYards, PullRules::MELEE_YARDS),
                                                WayRoundRules::Yards(pull.act.plan.open, pull.act.targetAt));
    PullAsks const asks{bot, picture, creature, pull.floor.get(), Awareness::Hidden(bot)};
    PullRules::Plan plan = PullRules::Find(in, tried, asks);
    float healthLost = 0.0f;
    if (plan.Found())
    {
        AwarenessRules::TargetAnswer const there = JudgedThere(bot, in, plan);
        healthLost = there.healthLost;
        if (!there.take)
        {
            plan.why = NoPull::Joins;
            plan.wait = false;
        }
    }
    if (plan.why == NoPull::NotYet)
    {
        // The bot stands from now on, not from the next look
        store.nextWatchMs = getMSTime();
        botAI->AddWork(BotWork::Steer);
        return plan;
    }
    if (pull.budget.openCalls > 1 && !pull.act.Runs())
        AnsweredRow(bot, pull, target, plan.why, now);
    PullBudgetRules::Answered(pull.budget, plan, now, healthLost);
    if (plan.Found())
    {
        pull.plan = plan;
        pull.planId = target;
        pull.planMs = now;
    }
    botAI->AddWork(BotWork::Steer);  // until the floor is freed
    return plan;
}

// Whether a plan's places keep their distances from the picture's circles as they are now
bool HoldsNow(Player* bot, Picture const& picture, Spot const& open, Spot const& stand, std::uint64_t target)
{
    std::array<WayRoundRules::Circle, AwarenessRules::PICTURE_SIZE> circles;
    std::size_t count = 0;
    float const petYards = PetYards(bot);
    float const age = static_cast<float>(getMSTimeDiff(picture.builtMs, getMSTime())) / 1000.0f;
    for (std::size_t i = 0; i < picture.count; ++i)
        if (WayCircleRules::HasCircle(picture.units[i]))
            circles[count++] = WayCircleRules::CircleOf(picture.units[i], nullptr, age, petYards);
    return PullRules::Keeps(open, stand, target, circles.data(), count);
}

// Who fights the bot now, asked of the engine: the pull goes back in the step it is noticed in
struct Fighters
{
    bool target = false;
    bool others = false;
};
Fighters FightersOf(Player* bot, std::uint64_t target)
{
    Fighters fighters;
    for (Unit const* unit : bot->getAttackers())
        if (unit && unit->IsAlive())
            (unit->GetGUID().GetRawValue() == target ? fighters.target : fighters.others) = true;
    // One that goes for the bot's pet comes along with the bot
    if (Creature const* const creature = ObjectAccessor::GetCreature(*bot, ObjectGuid(target)))
        if (Unit const* const victim = creature->GetVictim(); victim && victim->GetOwnerGUID() == bot->GetGUID())
            fighters.target = true;
    return fighters;
}

char const* WordOf(ShotHeld held)
{
    constexpr std::array<char const*, 7> WORDS{"none", "weapon", "moves", "casts", "refused", "failed", "attacks"};
    return WORDS[static_cast<std::size_t>(held)];
}

void NoteShotHeld(PullStore& pull, ShotHeld held)
{
    if (pull.shotHeld == held)
        return;
    pull.shotHeld = held;
    pull.shotHeldMs = Now();
}

// The pull that is carried out is over
void EndAct(Player* bot, Store& store, PullActRules::State const& act, PullActRules::End end)
{
    Awareness::EndPullPet(GET_PLAYERBOT_AI(bot), end == PullActRules::End::Fight);
    PullStore& pull = *store.pull;
    std::uint32_t const now = Now();
    Creature const* const creature = ObjectAccessor::GetCreature(*bot, ObjectGuid(act.id));
    WorldLogFormat::Alternatives alternatives;
    alternatives.Add({"guid", static_cast<float>(ObjectGuid(act.id).GetCounter())});
    if (creature)
        alternatives.Add({"drawn", creature->GetExactDist2d(act.targetAt.x, act.targetAt.y)});
    // A row holds five: after a refused shot the cast check's last answer (CombatTally::CastRefusal) takes this place
    if (pull.shotRefusal != CombatTally::CastRefusal::None)
        alternatives.Add({"refusal", static_cast<float>(pull.shotRefusal)});
    else
        alternatives.Add({"to_stand", bot->GetExactDist2d(act.plan.stand.x, act.plan.stand.y)});
    if (act.plan.shoots)
        alternatives.Add({"shots", static_cast<float>(pull.shots)});
    if (pull.shotHeld != ShotHeld::None)
        alternatives.Add({WordOf(pull.shotHeld), static_cast<float>(now - pull.shotHeldMs) / 1000.0f});
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Target, "pull_end", PullActRules::Word(end),
                       static_cast<float>(now - act.beganMs) / 1000.0f, alternatives, ObjectGuid(act.id).GetEntry());
    if (PullActRules::Failed(act, end, now))
        PullBudgetRules::Fail(pull.budget, act.id, act.targetAt, now);
    else if (pull.budget.openId == act.id)
        PullBudgetRules::Drop(pull.budget);
    pull.planId = 0;
    pull.act = PullActRules::State{};
}

// What is known of the creature's pull; false: nothing
bool Tell(Player* bot, Picture const& picture, Seen const& seen, PullStore const* pull,
          AwarenessRules::TargetAnswer& answer)
{
    if (!pull)
        return false;
    auto const holds = [&](PullBudgetRules::Kept const& kept)
    { return HoldsNow(bot, picture, kept.open, kept.stand, kept.id); };
    PullBudgetRules::Kept const* kept = nullptr;
    Said const said = PullBudgetRules::Read(pull->budget, seen.guid, {seen.x, seen.y, seen.z}, Now(), holds, &kept);
    if (said == Said::Unasked)
        return false;
    if (said == Said::Open)
    {
        answer.asks = true;
        answer.reason = AwarenessRules::TargetReason::Unknown;
    }
    else if (said == Said::Found)
    {
        answer.pull = answer.planned = true;
        answer.points = {kept->shoots,  kept->open.x,  kept->open.y,  kept->open.z,
                         kept->stand.x, kept->stand.y, kept->stand.z, kept->healthLost};
    }
    return true;
}
}  // namespace

void AnswerPull(PlayerbotAI* botAI, std::uint64_t target, AwarenessRules::TargetAnswer& answer, bool mayCall)
{
    Player* const bot = botAI->GetBot();
    // With mates beside it the bot does not pull: they would go to the creature. Its own pet follows it until the
    // fight. A formation comes from any distance
    if (answer.mates || answer.joins.formation || !MayPull(botAI, bot))
        return;
    // Once more after a call, with its answer
    for (bool called : {false, true})
    {
        Picture const& picture = Awareness::Look(botAI);
        std::int16_t const slot = AwarenessRules::SlotOf(picture, target);
        Creature const* const creature = ObjectAccessor::GetCreature(*bot, ObjectGuid(target));
        if (slot < 0 || !creature)
            return;
        Seen const& seen = picture.units[slot];
        if (Tell(bot, picture, seen, botAI->steering ? botAI->steering->pull.get() : nullptr, answer))
            return;
        PullRules::Input const in = InputOf(botAI, bot, picture, slot, creature);
        PullAsks const asks{bot, picture, creature, nullptr, Awareness::Hidden(bot)};
        if (!PullRules::Ahead(in, asks).Found())
            return;
        // Too far off for the points: the call comes when the bot is nearer
        if (WayRoundRules::Yards(in.way.bot, {seen.x, seen.y, seen.z}) > in.way.numbers.sightYards)
        {
            answer.pull = true;
            answer.points.shoots = in.shotYards > 0.0f;
            return;
        }
        Store* const store = mayCall && !called ? StoreForPull(botAI, bot) : nullptr;
        if (!store)
            break;
        if (!store->pull)
        {
            store->pull = std::make_unique<PullStore>();
            if (store->wayAsked)
                PullBudgetRules::NoteWay(store->pull->budget, store->wayAskedMs);
        }
        if (!PullBudgetRules::MayCall(store->pull->budget, target, Now()))
            break;
        Call(botAI, bot, *store, target);
    }
    answer.asks = true;
    answer.reason = AwarenessRules::TargetReason::Unknown;
}

void NoteWayAsked(Store& store)
{
    store.wayAsked = true;
    store.wayAskedMs = Now();
    if (store.pull)
        PullBudgetRules::NoteWay(store.pull->budget, store.wayAskedMs);
}

std::uint64_t StandsForPull(PlayerbotAI const* botAI)
{
    PullStore const* const pull = botAI->steering ? botAI->steering->pull.get() : nullptr;
    return pull && PullBudgetRules::Stands(pull->budget, Now()) ? pull->budget.openId : 0;
}

bool PullRuns(Store const& store) { return store.pull && store.pull->act.Runs(); }

bool BeginAct(PlayerbotAI* botAI, Player* bot, Store& store, std::uint64_t target)
{
    if (!store.pull || store.fightArmed || !MayPull(botAI, bot))
        return false;
    PullStore& pull = *store.pull;
    Picture const& picture = Awareness::Look(botAI);
    std::int16_t const slot = AwarenessRules::SlotOf(picture, target);
    Creature const* const creature = ObjectAccessor::GetCreature(*bot, ObjectGuid(target));
    AwarenessRules::TargetAnswer answer;
    if (slot < 0 || !creature || !Tell(bot, picture, picture.units[slot], &pull, answer) || !answer.planned ||
        !answer.pull)
        return false;
    PullBudgetRules::Drop(pull.budget);
    std::uint32_t const now = Now();
    Spot const here{bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    PullRules::Plan plan;
    if (pull.planId == target && now - pull.planMs <= PullActRules::AGAIN_MS &&
        WayRoundRules::Yards(pull.plan.way.points[0], here) <= PullActRules::MOVED_YARDS)
        plan = pull.plan;
    else
    {
        // Its way is asked first
        plan.why = NoPull::None;
        plan.shoots = answer.points.shoots;
        plan.open = {answer.points.openX, answer.points.openY, answer.points.openZ};
        plan.stand = {answer.points.standX, answer.points.standY, answer.points.standZ};
        if (pull.planId == target)
        {
            plan.corner = pull.plan.corner;
            plan.comesSeconds = pull.plan.comesSeconds;
        }
    }
    pull.shotMs = 0;
    pull.shots = 0;
    pull.shotHeld = ShotHeld::None;
    pull.shotRefusal = CombatTally::CastRefusal::None;
    PullActRules::Begin(pull.act, target, plan,
                        {creature->GetPositionX(), creature->GetPositionY(), creature->GetPositionZ()}, now);
    if (ComesOut(creature, picture.units[slot], plan))
        Awareness::BeginPullPet(botAI, target);
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Target, "pull",
                       plan.corner   ? "corner"
                       : plan.shoots ? "shot"
                                     : "melee",
                       WayRoundRules::Yards(here, plan.open),
                       {{"guid", static_cast<float>(ObjectGuid(target).GetCounter())},
                        {"open_x", plan.open.x},
                        {"open_y", plan.open.y},
                        {"stand_x", plan.stand.x},
                        {"stand_y", plan.stand.y}},
                       ObjectGuid(target).GetEntry());
    return true;
}

PullActRules::Result StepAct(PlayerbotAI* botAI, Player* bot, Store& store)
{
    PullActRules::State& act = store.pull->act;
    PullActRules::State const before = act;
    std::uint32_t const now = Now();
    Creature const* const creature = ObjectAccessor::GetCreature(*bot, ObjectGuid(act.id));
    Fighters const fighters = FightersOf(bot, act.id);
    PullActRules::Facts f;
    f.nowMs = now;
    f.bot = {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    f.target = act.targetAt;
    f.canAct = bot->IsAlive() && !bot->IsInFlight() && !bot->GetTransport() && !bot->GetVehicle() &&
               !Awareness::Fleeing(botAI) && !SteeringRules::Holds(store.list, SourceValue(Source::PvpFlight));
    f.noticed = fighters.target;
    f.others = fighters.others;
    f.victim = bot->GetVictim() && bot->GetVictim()->GetGUID().GetRawValue() == act.id;
    f.shot = store.pull->shotMs && now - store.pull->shotMs < SHOT_FLIES_MS;
    // A marked creature is not pulled: the mark of one left as out of reach sleeps while the bot is elsewhere (KE2e)
    // and may hold again on the pull's way
    f.gone = !creature || !creature->IsAlive() || creature->IsInEvadeMode() ||
             (!f.noticed &&
              ((creature->GetVictim() && bot->GetVictim() != creature) || CombatTarget::Marked(botAI, creature)));
    if (creature && !f.gone)
        f.target = {creature->GetPositionX(), creature->GetPositionY(), creature->GetPositionZ()};
    if (!f.noticed)
    {
        Picture const& picture = Awareness::Look(botAI);
        if (std::int16_t const slot = AwarenessRules::SlotOf(picture, act.id); slot >= 0)
            f.attentive = WayCircleRules::HasCircle(picture.units[slot]);
        f.holds = HoldsNow(bot, picture, act.plan.open, act.plan.stand, act.id);
    }
    PullActRules::Result const result = PullActRules::Step(
        act, f,
        [&](PullRules::Plan& plan)
        {
            if (!PullBudgetRules::MayCall(store.pull->budget, before.id, now) || !StoreForPull(botAI, bot))
                return false;
            plan = Call(botAI, bot, store, before.id, static_cast<float>(PullActRules::SpentMs(before, now)) / 1000.0f,
                        act.missed > 0);
            return true;
        });
    // Ended with no shot from a victim in hand
    if (result.end == PullActRules::End::Fight && before.phase == PullActRules::Phase::Shoots && f.victim && !f.shot)
        NoteShotHeld(*store.pull, ShotHeld::Attacks);
    if (result.end != PullActRules::End::None)
        EndAct(bot, store, before, result.end);
    return result;
}

bool ShootsToDraw(PlayerbotAI* botAI, Player* bot, Store& store)
{
    PullStore& pull = *store.pull;
    PullRules::Plan const& plan = pull.act.plan;
    if (!plan.shoots || plan.comesSeconds <= 0.0f)
        return false;
    Creature* const creature = ObjectAccessor::GetCreature(*bot, ObjectGuid(pull.act.id));
    std::uint32_t const spell = WeaponShot(bot);
    botAI->castRefusal = CombatTally::CastRefusal::None;
    ShotHeld const held = !creature || !spell                            ? ShotHeld::Weapon
                          : bot->isMoving()                              ? ShotHeld::Moves
                          : bot->IsNonMeleeSpellCast(false)              ? ShotHeld::Casts
                          : !botAI->CanCastSpell(spell, creature, false) ? ShotHeld::Refused
                          : !botAI->CastSpell(spell, creature)           ? ShotHeld::Failed
                                                                         : ShotHeld::None;
    NoteShotHeld(pull, held);
    if (held == ShotHeld::Refused)
        pull.shotRefusal = botAI->castRefusal;
    if (held == ShotHeld::None)
    {
        pull.shotMs = std::max<std::uint32_t>(Now(), 1);
        ++pull.shots;
    }
    return true;
}

PullActRules::End HandOverAct(Player* bot, Store& store, PullRules::Plan& plan, std::uint64_t& creature)
{
    PullActRules::State const act = store.pull->act;
    Fighters const fighters = FightersOf(bot, act.id);
    // One the bot attacks comes for it with the first blow; led back before that, it would stay where it is
    bool const strikes = bot->GetVictim() && bot->GetVictim()->GetGUID().GetRawValue() == act.id;
    if (strikes && !fighters.target && !fighters.others)
        return PullActRules::End::None;
    Creature const* const enemy = ObjectAccessor::GetCreature(*bot, ObjectGuid(act.id));
    bool const comes = fighters.target || (enemy && !enemy->IsAlive());
    PullActRules::End const end = comes && !fighters.others ? PullActRules::End::Fight : PullActRules::End::Joined;
    plan = act.plan;
    creature = act.id;
    EndAct(bot, store, act, end);
    return end;
}

bool StepPull(PlayerbotAI* botAI, Player* bot, Store& store)
{
    if (!store.pull)
        return false;
    if (PullRuns(store))
    {
        // Its own steps ask. Another took the walk source from it
        if (!store.fightArmed && !SteeringRules::Holds(store.list, SourceValue(Source::Walk)))
            EndAct(bot, store, store.pull->act, PullActRules::End::Stopped);
        return true;
    }
    PullBudgetRules::Budget& budget = store.pull->budget;
    std::uint32_t const now = Now();
    if (std::uint64_t const target = budget.openId)
    {
        if (!MayPull(botAI, bot))
            PullBudgetRules::Drop(budget);
        else if (PullBudgetRules::Expire(budget, now))
            AnsweredRow(bot, *store.pull, target, budget.tried.why, now);
        else if (PullBudgetRules::MayCall(budget, target, now))
            if (StoreForPull(botAI, bot))
                Call(botAI, bot, store, target);
    }
    if (!PullBudgetRules::Idle(budget, now))
        return true;
    store.pull->floor.reset();
    if (!PullBudgetRules::Forgets(budget, now))
        return true;
    store.pull.reset();
    return false;
}
}  // namespace Steering
