/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "FleeAttackersAction.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "AiObjectContext.h"
#include "Event.h"
#include "EventLog.h"
#include "FleeConfig.h"
#include "FleeEntries.h"
#include "HinderRules.h"
#include "ItemUsable.h"
#include "Log.h"
#include "Map.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PvpThreat.h"
#include "PvpValues.h"
#include "Steering.h"
#include "Timer.h"
#include "WorldLog.h"
#include "WorldPvp.h"

namespace
{
// The entries' life without another check of the AI, the layer's most. A check of a bot that runs comes about every
// second, one after a hold much later (awareness found most of its flights' checks more than 2 s apart), and the
// entries follow the attackers meanwhile
constexpr uint32 ENTRIES_LAPSE_MS = SteeringRules::LAPSE_CAP_MS;
}  // namespace

bool FleeAttackersAction::Due(PlayerbotAI* botAI, FleeRules::Flight const& flight, bool wants)
{
    return FleeRules::Due(flight, wants, botAI->GetBot()->GetCombatManager().HasPvPCombat());
}

bool FleeAttackersAction::isUseful() { return bot->IsAlive(); }

bool FleeAttackersAction::Execute(Event /*event*/)
{
    FleeRules::Flight& flight = context->GetValue<FleeRules::Flight&>("flee flight")->Get();
    uint32 const nowMs = getMSTime();
    // A flight does not follow the bot to another map (a teleport): it is dropped
    if (flight.active && flight.mapId != bot->GetMapId())
    {
        flight = FleeRules::Flight();
        Steering::Clear(botAI, Steering::Source::PvpFlight);
    }

    std::vector<Unit*> const pursuers = Pursuers();
    uint32 const foes = pursuers.size();
    float const nearestYards = foes ? bot->GetExactDist2d(pursuers.front()) : 0.0f;
    FleeRules::Limits const limits{static_cast<float>(sPlayerbotAIConfig.Flee.EscapeYards),
                                   sPlayerbotAIConfig.Flee.CorneredSeconds * IN_MILLISECONDS,
                                   sPlayerbotAIConfig.Flee.BoundSeconds * IN_MILLISECONDS};
    if (!flight.active)
    {
        if (!FleeRules::Begins(flight, foes, nearestYards, limits))
            return false;
        FleeRules::Begin(flight, nearestYards, nowMs);
        ItemUse::MarkUsableDirty(botAI);  // item use WI16: the next fight offer sees the flight (speed, protection)
        flight.mapId = bot->GetMapId();
        flight.startX = bot->GetPositionX();
        flight.startY = bot->GetPositionY();
        LOG_DEBUG("playerbots", "[Flee] {} begins at ({:.1f}, {:.1f}, {:.1f}): {} foes, the nearest {:.1f} yd off",
                  bot->GetName(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), foes, nearestYards);
    }

    bool const canMove = IsMovingAllowed();
    SteeringRules::Report const* const step = Steering::FleesPlayers(botAI) ? Steering::Read(botAI) : nullptr;
    bool const noWay = step && step->state == SteeringRules::State::NoWay;
    FleeRules::Outcome const outcome = FleeRules::Judge(flight, foes, nearestYards, canMove, noWay, nowMs, limits);
    if (outcome != FleeRules::Outcome::None)
    {
        End(flight, outcome, foes, nearestYards, nowMs);
        return false;
    }
    // The tool first: a bot that stands turns to its pursuer for it, and the entries would send it off meanwhile
    if (Hinder(flight, pursuers, nearestYards, nowMs))
        return true;
    return Run(flight, pursuers, canMove, nowMs);
}

std::vector<Unit*> FleeAttackersAction::Pursuers() const
{
    std::vector<Unit*> pursuers;
    // The PvP combat references hold whoever attacks the bot or it attacked. (getAttackers() holds only the units
    // whose melee victim the bot is: no caster.) The references outlive a vanish: a hidden attacker does not count
    for (auto const& [guid, ref] : bot->GetCombatManager().GetPvPCombatRefs())
    {
        Unit* other = ref ? ref->GetOther(bot) : nullptr;
        if (!other || other->IsTotem())
            continue;
        // A pet stands for its owner: it is as fast as the bot and cannot be shaken, but it turns back when he falls
        // behind, and the way out leads away from him
        if (Player* const owner = other->GetCharmerOrOwnerPlayerOrPlayerItself();
            owner && owner->IsInWorld() && owner->GetMap() == bot->GetMap() && owner->IsAlive())
            other = owner;
        if (other->IsInWorld() && other->GetMapId() == bot->GetMapId() && other->IsAlive() &&
            !IsHiddenEnemyPlayer(bot, other) &&
            std::find(pursuers.begin(), pursuers.end(), other) == pursuers.end())
            pursuers.push_back(other);
    }
    std::sort(pursuers.begin(), pursuers.end(),
              [this](Unit const* a, Unit const* b) { return bot->GetExactDist2dSq(a) < bot->GetExactDist2dSq(b); });
    return pursuers;
}

bool FleeAttackersAction::Hinder(FleeRules::Flight& flight, std::vector<Unit*> const& pursuers, float nearestYards,
                                 uint32 nowMs)
{
    uint32 const sinceMs = nowMs - flight.startMs;
    bool const over = !flight.hinderNoted && sinceMs >= HinderRules::PRESS_MS;
    bool const asks = HinderRules::Asks(sinceMs, flight.hinders, nowMs - flight.hinderMs, nearestYards);
    if (!over && !asks)
        return false;

    auto const note = [&](char const* choice, char const* reason, Player const* foe)
    {
        flight.hinderNoted = true;
        if (!WorldLog::Active())
            return;
        WorldLogFormat::Alternatives alternatives;
        if (foe)
        {
            alternatives.Add({"class", static_cast<float>(foe->getClass())});
            alternatives.Add({"levels", static_cast<float>(foe->GetLevel()) - static_cast<float>(bot->GetLevel())});
        }
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::FightAnswer, choice, reason, static_cast<float>(sinceMs),
                           alternatives, foe ? foe->GetGUID().GetCounter() : 0);
    };

    // The nearest first; one who is held already needs no tool, and nobody presses one at a player he does not see
    std::vector<Player*> foes;
    bool held = false;
    for (Unit* const other : pursuers)
    {
        Player* const foe = other->ToPlayer();
        if (!foe || !bot->CanSeeOrDetect(foe))
            continue;
        if (foe->HasUnitState(UNIT_STATE_CONTROLLED))
            held = true;
        else
            foes.push_back(foe);
    }
    std::sort(foes.begin(), foes.end(),
              [this](Player const* a, Player const* b) { return bot->GetExactDistSq(a) < bot->GetExactDistSq(b); });

    for (Player* const foe : foes)
    {
        HinderRules::Foe const seen{
            HinderRules::PursuerOf(foe->getClass(), foe->IsInFeralForm(), foe->HasUnitState(UNIT_STATE_CASTING)),
            bot->GetDistance(foe), foe->HasAuraType(SPELL_AURA_MOD_DECREASE_SPEED),
            foe->HasAuraType(SPELL_AURA_PERIODIC_DAMAGE)};
        uint32 tried = 0;
        for (int best = HinderRules::Best(bot->getClass(), seen, tried); best != HinderRules::NONE;
             best = HinderRules::Best(bot->getClass(), seen, tried))
        {
            HinderRules::Tool const& tool = HinderRules::TOOLS[best];
            tried |= 1u << best;
            uint32 const spell = AI_VALUE2(uint32, "spell id", tool.spell);
            if (!spell || !bot->HasSpell(spell))
                continue;
            flight.hinderKnown = true;
            Unit* const target = tool.around ? static_cast<Unit*>(bot) : foe;
            if (!asks || !botAI->CanCastSpell(spell, target))
                continue;
            if (botAI->CastSpell(spell, target))
            {
                ++flight.hinders;
                flight.hinderMs = nowMs;
                note("hinder", HinderRules::Word(tool.hold), foe);
                WorldPvp::NoteAnswered(botAI);
                return true;
            }
            // It turns towards the pursuer first; later on it runs on instead
            if (sinceMs < HinderRules::PRESS_MS && !tool.around && !bot->HasInArc(static_cast<float>(M_PI), foe))
                return true;
        }
    }
    if (over)
        note("none", flight.hinderKnown ? "late" : foes.empty() && held ? "held" : "no_tool",
             foes.empty() ? nullptr : foes.front());
    return false;
}

void FleeAttackersAction::End(FleeRules::Flight& flight, FleeRules::Outcome outcome, uint32 foes, float nearestYards,
                              uint32 nowMs)
{
    float const yards = bot->GetExactDist2d(flight.startX, flight.startY);
    LOG_DEBUG("playerbots",
              "[Flee] {} at ({:.1f}, {:.1f}, {:.1f}) ends {} after {:.1f} s: {:.1f} yd from its start, {} foes, the "
              "nearest {:.1f} yd off",
              bot->GetName(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), FleeRules::Word(outcome),
              (nowMs - flight.startMs) / 1000.0f, yards, foes, nearestYards);
    // The row's id: the nearest attacker's yards at the end (at least 1), 0 when none is left
    if (WorldLog::Active())
        EventLog::Emit(bot, EventLog::EventType::Flee, FleeRules::Word(outcome),
                       foes ? std::max<uint32>(1, static_cast<uint32>(std::lround(nearestYards))) : 0,
                       static_cast<int64>(std::lround(yards)));
    FleeRules::End(flight, outcome);
    Steering::Clear(botAI, Steering::Source::PvpFlight);
}

bool FleeAttackersAction::Run(FleeRules::Flight& flight, std::vector<Unit*> const& pursuers, bool canMove, uint32 nowMs)
{
    std::array<FleeRules::Foe, FleeRules::FOES_MAX> foes{};
    std::size_t const foeCount = std::min(pursuers.size(), foes.size());
    for (std::size_t i = 0; i < foeCount; ++i)
        foes[i] = {pursuers[i]->GetGUID().GetRawValue(), {pursuers[i]->GetPositionX(), pursuers[i]->GetPositionY()}};

    // The other enemy players it keeps away from: a bot that left its fight looks for them again
    WorldPvp::NearThreats const near = WorldPvp::LookForThreats(botAI);
    float const reachYards = WorldPvp::ThreatReachYards(near.threat);
    std::array<FleeRules::Threat, FleeRules::THREATS_MAX> threats{};
    std::size_t threatCount = 0;
    for (std::size_t i = 0; i < near.count && threatCount < threats.size(); ++i)
        if (std::find(pursuers.begin(), pursuers.end(), near.each[i].player) == pursuers.end())
            threats[threatCount++] = {near.each[i].player->GetGUID().GetRawValue(), reachYards};

    SteeringRules::Point const at{bot->GetPositionX(), bot->GetPositionY()};
    if (!flight.way || nowMs - flight.lookMs >= FleeRules::LOOK_AGAIN_MS)
    {
        PerfMonitorScope const scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "Flee attackers")
                                                              : nullptr);
        flight.lookMs = nowMs;
        flight.way = FleeRules::WayOut({at.x, at.y, bot->GetPositionZ()},
                                       FleeRules::AwayAngle(at, bot->GetOrientation(), foes.data(), foeCount),
                                       flight.way, [this](FleeRules::Place const& from, float angle, float yards)
                                       { return Steering::GroundFrom(bot, from.x, from.y, from.z, angle, yards); });
    }
    std::array<SteeringRules::Entry, FleeRules::FLEE_ENTRIES_MAX> entries{};
    std::size_t const count =
        FleeRules::EntriesOf(at, *flight.way, foes.data(), foeCount, threats.data(), threatCount, entries);
    Steering::Set(botAI, Steering::Source::PvpFlight, entries.data(), count, ENTRIES_LAPSE_MS);
    // Its step now, not at the bot's next update: the first yards count most, and the answer is this check's
    Steering::Update(botAI, bot);
    SteeringRules::Report const* const step = Steering::Read(botAI);
    // Not free to move (rooted, stunned, feared) or nowhere to go (blocked all round; a lift's deck, where the layer
    // orders nothing): the bot may fight back where it stands. The entries stay, so it runs at the layer's first step
    // that finds a way
    if (!canMove || !step || step->state == SteeringRules::State::CannotMove ||
        step->state == SteeringRules::State::NoWay || step->state == SteeringRules::State::NoGround)
        return false;

    // It runs: it attacks nobody meanwhile (a bot that could not move may have fought back)
    if (bot->GetVictim())
        bot->AttackStop();
    context->GetValue<Unit*>("current target")->Set(nullptr);
    return true;
}
