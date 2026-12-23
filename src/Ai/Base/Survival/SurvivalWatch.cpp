/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "SurvivalWatch.h"

#include <algorithm>
#include <string>

#include "AiObjectContext.h"
#include "AnswerRules.h"
#include "BotTactics.h"
#include "CcTacticStrategy.h"
#include "GenericSpellActions.h"
#include "ItemUsable.h"
#include "Live.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ProtectRules.h"
#include "PvpTestCounters.h"
#include "ReachRule.h"
#include "SpecTableStrategy.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "SurvivalPick.h"
#include "Timer.h"
#include "WorldLog.h"

namespace
{
using State = PvpTestSurvivalState;

constexpr float DUE_SECONDS = 4.0f;    // under this an answer is due
constexpr uint32 DUE_MS = 500;         // a person needs this long to press it
constexpr float HELD_SECONDS = 3.0f;   // a control that counts
constexpr float HELD_DEATH_S = 2.0f;   // what was left of a control at a death that a break could have changed
constexpr float IDLE_SECONDS = 6.0f;   // a group that lives longer needs no break
constexpr float HEALER_RANGE = 35.0f;  // the reach of a heal, a step less
constexpr float LIVE_MOST_S = 30.0f;   // a longer reading counts as this
constexpr uint32 HIT_BEFORE_MS = 1500;
constexpr uint32 BIG_WATCH_MS = 3000;  // the time after a big press
constexpr uint32 SPELL_PVP_TRINKET = 42292;

State& StateOf(PlayerbotAI* botAI) { return const_cast<PvpTestCounterBlock&>(botAI->GetPvpTestCounters()).Survival; }

struct Held
{
    uint32 spellId = 0;
    float leftS = 0.0f;
    AuraType type = SPELL_AURA_NONE;
    uint64 mechanics = 0;
};

// The longest loss of control on the bot
Held HeldBy(Player* bot)
{
    Held held;
    for (AuraType const type : {SPELL_AURA_MOD_STUN, SPELL_AURA_MOD_FEAR, SPELL_AURA_MOD_CONFUSE})
        for (AuraEffect const* effect : bot->GetAuraEffectsByType(type))
        {
            int32 const leftMs = effect->GetBase()->GetDuration();
            float const leftS = leftMs < 0 ? LIVE_MOST_S : static_cast<float>(leftMs) / 1000.0f;
            if (effect->GetCasterGUID() == bot->GetGUID() || leftS <= held.leftS)
                continue;
            held = Held{effect->GetSpellInfo()->Id, leftS, type,
                        effect->GetSpellInfo()->GetEffectMechanicMask(effect->GetEffIndex())};
        }
    return held;
}

bool BreakerReady(PlayerbotAI* botAI, uint64 mechanics)
{
    Player* const bot = botAI->GetBot();
    SpecTableStrategy* const strategy = SpecTableStrategy::Of(botAI);
    if (!strategy)
        return false;
    AiObjectContext* const context = botAI->GetAiObjectContext();
    for (std::size_t i = 0; i < strategy->Table().count; ++i)
    {
        spec::Row const& row = strategy->Table().rows[i];
        if (row.kind != spec::Kind::MoveTool || row.purpose != spec::Purpose::Free || !(row.frees & mechanics))
            continue;
        CastSpellAction* const cast = dynamic_cast<CastSpellAction*>(context->GetAction(std::string(row.action)));
        if (Survival::Ready(bot, cast ? context->GetValue<uint32>("spell id", cast->getSpell())->Get() : 0))
            return true;
    }
    return CcTrinketReady(bot, botAI->GetTactics().GetCcState());
}

Player* HealerOf(Player* bot)
{
    for (Player* const member : ReachRule::MembersInReach(bot))
        if (member != bot && member->IsAlive() && PlayerbotAI::IsHeal(member))
            return member;
    return nullptr;
}

// A break that saved nobody was for nothing, unless the target died while the control would have held
void WatchBreak(PlayerbotAI* botAI, State& state, uint32 nowMs)
{
    if (!state.breakUntil)
        return;
    Unit const* const target =
        state.breakTarget ? ObjectAccessor::GetUnit(*botAI->GetBot(), ObjectGuid(state.breakTarget)) : nullptr;
    bool const killed = target && !target->IsAlive();
    if (!killed && static_cast<int32>(state.breakUntil - nowMs) > 0)
        return;
    if (!killed)
        botAI->CountTactic(TacticCounter::SvBreaksIdle);
    state.breakUntil = 0;
}

bool Drinks(Player* bot)
{
    if (!bot->IsSitState())
        return false;
    for (AuraType const type : {SPELL_AURA_MOD_POWER_REGEN, SPELL_AURA_PERIODIC_DUMMY, SPELL_AURA_OBS_MOD_POWER})
        for (AuraEffect const* effect : bot->GetAuraEffectsByType(type))
        {
            SpellSpecificType const specific = effect->GetSpellInfo()->GetSpellSpecific();
            if (specific == SPELL_SPECIFIC_DRINK || specific == SPELL_SPECIFIC_FOOD_AND_DRINK)
                return true;
        }
    return false;
}

void WatchDrink(PlayerbotAI* botAI, State& state, uint32 passedMs)
{
    Player* const bot = botAI->GetBot();
    uint32 const full = bot->GetMaxPower(POWER_MANA);
    bool const seated = full && Drinks(bot);
    uint32 const mana = bot->GetPower(POWER_MANA);
    if (seated && !state.seated)
    {
        state.drinkPaid = false;
        state.manaGain = 0;
    }
    else if (seated)
    {
        uint32 const gain = mana > state.mana ? mana - state.mana : 0;
        state.manaGain += gain;
        botAI->CountTactic(TacticCounter::SvSeatedMs, std::min<uint32>(passedMs, 1000));
        botAI->CountTactic(TacticCounter::SvDrinkMana, static_cast<uint32>(uint64{gain} * 1000 / full));
        if (!state.drinkPaid && state.manaGain * 50ull >= full)
        {
            state.drinkPaid = true;
            botAI->CountTactic(TacticCounter::SvDrinkPaid);
        }
    }
    state.seated = seated;
    state.mana = mana;
}

void WatchMates(PlayerbotAI* botAI, State& state, Survival::Answers const& ready, bool free, uint32 nowMs)
{
    Player* const bot = botAI->GetBot();
    std::array<State::Mate, State::MATES> seen{};
    std::size_t count = 0;
    for (Player* const member : ReachRule::MembersInReach(bot))
    {
        if (member == bot || count == seen.size())
            continue;
        State::Mate mate;
        mate.guid = member->GetGUID().GetRawValue();
        mate.alive = member->IsAlive();
        auto const before = std::find_if(state.mates.begin(), state.mates.end(),
                                         [&mate](State::Mate const& known) { return known.guid == mate.guid; });
        bool const known = before != state.mates.end();
        if (mate.alive)
        {
            float const liveS = Live::Of(botAI, member).liveS;
            state.leastS = std::min(state.leastS, liveS);
            if (ready.mateTool && free && liveS < DUE_SECONDS)
                mate.readyMs = known && before->readyMs ? before->readyMs : nowMs;
        }
        else if (known && before->alive)
        {
            botAI->CountTactic(TacticCounter::SvMateDeaths);
            if (before->readyMs && nowMs - before->readyMs >= DUE_MS)
                botAI->CountTactic(TacticCounter::SvMateReady);
        }
        seen[count++] = mate;
    }
    state.mates = seen;
}
}  // namespace

void SurvivalWatch::Tick(PlayerbotAI* botAI)
{
    State& state = StateOf(botAI);
    uint32 const nowMs = std::max<uint32>(getMSTime(), 1);
    uint32 const passedMs = nowMs - state.lastMs;
    if (state.lastMs && passedMs < State::SAMPLE_MS)
        return;
    state.lastMs = nowMs;

    Player* const bot = botAI->GetBot();
    if (!bot->IsAlive())
        return;
    if (state.dead)
        state = State{nowMs};

    // an immunity lets no damage through, so the enemies who are at the bot count, not only the hits
    if (state.bigMs)
    {
        ItemUse::BotUsable const* const usable = botAI->botUsable.get();
        state.bigNeeded = state.bigNeeded || Survival::PlayersOn(bot) || (usable && usable->loss.HitSince(state.bigMs));
        if (state.bigNeeded || nowMs - state.bigMs >= BIG_WATCH_MS)
        {
            if (!state.bigNeeded)
            {
                botAI->CountTactic(TacticCounter::SvBigIdle);
                WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Survive, "press", "idle", state.leastS, {},
                                   state.bigSpell);
            }
            state.bigMs = 0;
        }
    }

    float const liveS = Live::FightsPlayers(bot) ? Live::Of(botAI, bot).liveS : LiveRules::NO_LOSS_SECONDS;
    state.liveS[state.count++ % State::SAMPLES] = liveS;
    state.leastS = liveS;

    WatchBreak(botAI, state, nowMs);
    WatchDrink(botAI, state, passedMs);

    Held const held = HeldBy(bot);
    if (held.spellId != state.heldSpell)
    {
        state.heldSpell = held.spellId;
        state.heldSince = nowMs;
        state.heldCounted = false;
    }
    state.heldLeftS = held.leftS;
    if (held.spellId && !state.heldCounted && held.leftS >= HELD_SECONDS)
    {
        state.heldCounted = true;
        botAI->CountTactic(TacticCounter::SvHeld);
    }
    state.breakerReady = held.spellId && BreakerReady(botAI, held.mechanics);

    if (!Live::FightsPlayers(bot))
    {
        state.readySince = 0;
        return;
    }
    Survival::Answers const ready = Survival::ReadyAnswers(botAI, held.type, held.spellId);
    // a healer's own heals are no answer that waits: only the tools of the table
    bool const due = liveS < DUE_SECONDS && ready.selfTool;
    state.readySpell = ready.selfSpell;
    if (!due)
        state.readySince = 0;
    else if (!state.readySince)
        state.readySince = nowMs;

    WatchMates(botAI, state, ready, !held.spellId, nowMs);

    if (!PlayerbotAI::IsHeal(bot))
        if (Player* const healer = HealerOf(bot);
            healer && (!bot->IsWithinDistInMap(healer, HEALER_RANGE) || !bot->IsWithinLOSInMap(healer)))
            botAI->CountTactic(TacticCounter::SvFarMs, std::min<uint32>(passedMs, 1000));
}

void SurvivalWatch::Cast(PlayerbotAI* botAI, uint32 spellId)
{
    State& state = StateOf(botAI);
    if (state.heldSpell && !botAI->GetBot()->HasAura(state.heldSpell) && spellId)
    {
        SpellInfo const* const info = sSpellMgr->GetSpellInfo(spellId);
        bool const frees = spellId == SPELL_PVP_TRINKET || (info && info->HasAura(SPELL_AURA_MECHANIC_IMMUNITY));
        if (frees)
        {
            botAI->CountTactic(TacticCounter::SvBreaks);
            if (state.leastS >= IDLE_SECONDS)
            {
                Unit* const target = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
                state.breakTarget = target ? target->GetGUID().GetRawValue() : 0;
                state.breakUntil = std::max<uint32>(getMSTime() + static_cast<uint32>(state.heldLeftS * 1000.0f), 1);
            }
            state.heldSpell = 0;
        }
    }
    AnswerRules::Tool const tool = Survival::ToolOf(spellId);
    if (tool.kind == AnswerRules::Kind::None || tool.kind == AnswerRules::Kind::Control || !tool.instant)
        return;
    if (tool.big)
    {
        botAI->CountTactic(TacticCounter::SvBig);
        botAI->CountTactic(TacticCounter::SvBigHealth, static_cast<uint32>(botAI->GetBot()->GetHealthPct()));
        float const liveS = state.count ? state.liveS[(state.count - 1) % State::SAMPLES] : LIVE_MOST_S;
        botAI->CountTactic(TacticCounter::SvBigLive, static_cast<uint32>(std::min(liveS, LIVE_MOST_S) * 10.0f));
        WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::Survive, "press", "big", liveS,
                           {{"health", botAI->GetBot()->GetHealthPct()}}, spellId);
        state.bigMs = std::max<uint32>(getMSTime(), 1);
        state.bigSpell = spellId;
        // the enemies leave an immune bot alone, so who was at it at the press counts
        ItemUse::BotUsable const* const usable = botAI->botUsable.get();
        state.bigNeeded = Survival::PlayersOn(botAI->GetBot()) ||
                          (usable && usable->loss.HitSince(state.bigMs - std::min(state.bigMs, HIT_BEFORE_MS)));
    }
    else if (!PlayerbotAI::IsHeal(botAI->GetBot()))
        botAI->CountTactic(TacticCounter::SvSmall);
}

void SurvivalWatch::Died(PlayerbotAI* botAI)
{
    State& state = StateOf(botAI);
    if (state.dead)
        return;
    state.dead = true;
    uint32 const nowMs = getMSTime();
    botAI->CountTactic(TacticCounter::SvDeaths);
    if (state.readySince && nowMs - state.readySince >= DUE_MS)
    {
        botAI->CountTactic(TacticCounter::SvDeathsReady);
        botAI->CountTactic(TacticCounter::SvReadyMs, nowMs - state.readySince);
        WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::Survive, "died", "ready", state.leastS, {},
                           state.readySpell);
    }
    if (state.heldSpell && state.heldLeftS >= HELD_DEATH_S && state.breakerReady)
        botAI->CountTactic(TacticCounter::SvDeathsHeld);

    auto const read = [&state, botAI](uint32 seconds, TacticCounter sum, TacticCounter number)
    {
        uint32 const back = seconds * 1000 / State::SAMPLE_MS;
        if (state.count < back)
            return;
        float const liveS = state.liveS[(state.count - back) % State::SAMPLES];
        botAI->CountTactic(sum, static_cast<uint32>(std::min(liveS, LIVE_MOST_S) * 10.0f));
        botAI->CountTactic(number);
    };
    read(3, TacticCounter::SvLive3, TacticCounter::SvLive3N);
    read(6, TacticCounter::SvLive6, TacticCounter::SvLive6N);
}
