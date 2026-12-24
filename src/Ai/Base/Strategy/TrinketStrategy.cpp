/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "TrinketStrategy.h"

#include <vector>

#include "AiObjectContext.h"
#include "ArenaCc.h"
#include "BotTactics.h"
#include "BotTacticsInternal.h"
#include "CcState.h"
#include "ControlAuras.h"
#include "FocusState.h"
#include "Group.h"
#include "Item.h"
#include "ItemUse.h"
#include "Live.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PvpTestCounters.h"
#include "ReachRule.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "Without.h"

namespace
{
// Above the racials (+ 1: the old racial triggers' relevance, and the racials' share of cc matters, DT.3)
constexpr float PvpTrinketRelevance = ACTION_EMERGENCY + 2.0f;
constexpr float RacialBreakRelevance = ACTION_EMERGENCY + 1.0f;
constexpr float CcPartnerRangeYards = 40.0f;  // a partner further away does not make the bot's CC matter

// Known at the bot's skill (the gate's KnownFrom; full ability knows every tactic), whatever this window's use roll
bool CcTrinketKnown(PlayerbotAI* botAI)
{
    return (botAI->GetTactics().GetTacticGate().KnownMask & TacticBit(TacticId::Trinket)) != 0 ||
           botAI->GetTactics().HasFullSkillAbility();
}

// The worn PvP trinket (either trinket slot), or nullptr
Item* CcWornPvpTrinket(Player* bot)
{
    for (uint8 const slot : {EQUIPMENT_SLOT_TRINKET1, EQUIPMENT_SLOT_TRINKET2})
    {
        Item* const item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        if (item && CcIsPvpTrinket(item->GetTemplate()))
            return item;
    }

    return nullptr;
}

}  // namespace

bool CcTrinketReady(Player* bot, CcBotState const& /*state*/)
{
    if (bot->GetSpellHistory()->HasCooldown(SPELL_PVP_TRINKET))
        return false;

    Item* const item = CcWornPvpTrinket(bot);
    return item && bot->CanUseItem(item) == EQUIP_ERR_OK;
}

namespace
{
bool CcRacialReady(Player* bot, uint32 spellId)
{
    return bot->HasSpell(spellId) && !bot->GetSpellHistory()->HasCooldown(spellId);
}

// A partner (another group member on the bot's map, alive, within CcPartnerRangeYards) at or below the line
bool CcPartnerLow(Player* bot, uint8 lowHealthPct)
{
    Group* const group = bot->GetGroup();
    if (!group)
        return false;

    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* const member = ref->GetSource();
        if (member && member != bot && ReachRule::InReach(bot, member) && member->IsAlive() && member->IsInMap(bot) &&
            member->GetHealthPct() <= lowHealthPct && bot->IsWithinDistInMap(member, CcPartnerRangeYards))
            return true;
    }

    return false;
}

}  // namespace

bool CcIsPvpTrinket(ItemTemplate const* proto)
{
    if (!proto)
        return false;

    for (uint8 i = 0; i < MAX_ITEM_PROTO_SPELLS; ++i)
    {
        if (proto->Spells[i].SpellId == static_cast<int32>(SPELL_PVP_TRINKET))
            return true;
    }

    return false;
}

CcBreaker CcBreakAnswer(PlayerbotAI* botAI)
{
    if (!botAI->TacticEnabledHere(TacticId::Trinket))
        return CcBreaker::None;

    CcBotState& state = botAI->GetTactics().GetCcState();
    uint32 const nowMs = getMSTime();
    if (FocusBefore(nowMs, state.BreakUntilMs))
        return state.BreakWith;

    state.BreakUntilMs = nowMs + CC_BREAK_REFRESH_MS;
    state.BreakWith = CcBreaker::None;
    state.BreakAuraSpell = 0;
    // A bot that knows the tactic and forgot it this window (the gate's use roll) does nothing; below the known skill
    // a bot breaks without telling what matters (ShouldBreakCcUnknowing)
    Player* const bot = botAI->GetBot();
    bool const known = CcTrinketKnown(botAI);
    CcAuraSeen worst;
    if (!bot->IsAlive() || (known && !botAI->GetTactics().TacticActive(TacticId::Trinket)) ||
        !CcWorstOnSelf(bot, worst))
        return CcBreaker::None;

    CcParams const& params = state.Params;
    CcBreakView view;
    view.Kind = worst.Kind;
    view.RemainingMs = worst.LeftMs;
    view.SelfLow = bot->GetHealthPct() <= params.BreakLowHealthPct;
    view.PartnerLow = !view.SelfLow && CcPartnerLow(bot, params.BreakLowHealthPct);
    view.Burst = false;  // G5d's "under burst" feeds it
    uint64 const seed = bot->GetGUID().GetCounter();
    if (!(known ? ShouldBreakCc(view, params, seed, nowMs) : ShouldBreakCcUnknowing(view, params, seed, nowMs)))
        return CcBreaker::None;

    CcBreakOptions ready;
    ready.Trinket = CcTrinketReady(bot, state);
    ready.EveryMan = CcRacialReady(bot, SPELL_EVERY_MAN);
    ready.Forsaken = CcRacialReady(bot, SPELL_FORSAKEN);
    ready.EscapeArtist = CcRacialReady(bot, SPELL_ESCAPE_ARTIST);
    state.BreakWith = PickCcBreaker(worst.Mechanics, ready);
    state.BreakMatters = known && CcMatters(view, params);
    state.BreakKind = worst.Kind;
    state.BreakAuraSpell = worst.Base->GetId();
    state.BreakAuraAgeMs = worst.AgeMs;
    state.BreakLeftMs = worst.LeftMs;
    return state.BreakWith;
}

void CcNoteBreakCast(PlayerbotAI* botAI, uint32 spellId)
{
    // CF.340: breakMs at every break; one the tactic did not answer (the old triggers' racials) with the age noted
    // before its cast (CcNoteCountedCast)
    CcBotState& state = botAI->GetTactics().GetCcState();
    uint32 const notedAgeMs = state.CountedBreakAgeMs;
    state.CountedBreakAgeMs = 0;
    if (!botAI->TacticEnabledHere(TacticId::Trinket) || state.BreakWith == CcBreaker::None || !state.BreakAuraSpell)
    {
        botAI->CountTactic(TacticCounter::BreakMs, notedAgeMs);
        return;
    }

    uint32 const nowMs = getMSTime();
    uint32 const answeredMs = state.BreakUntilMs - CC_BREAK_REFRESH_MS;
    uint32 const ageMs = state.BreakAuraAgeMs + (FocusBefore(answeredMs, nowMs) ? nowMs - answeredMs : 0);
    ++state.Breaks;
    state.LastBreakAgeMs = ageMs;
    if (!state.BreakMatters)
    {
        ++state.WastedBreaks;
        botAI->CountTactic(TacticCounter::BreakWasted);
    }

    botAI->CountTactic(TacticCounter::BreakMs, ageMs);
    Player* const bot = botAI->GetBot();
    SpellInfo const* const auraInfo = sSpellMgr->GetSpellInfo(state.BreakAuraSpell);
    LOG_TRACE("playerbots",
              "CC break: {} {} ({}) broke {} ({}, kind {}) after {} ms, {} ms left, {}, health {:.0f} %, at {} ms",
              bot->GetName(), CcBreakerAction(state.BreakWith), spellId, auraInfo ? auraInfo->SpellName[0] : "?",
              state.BreakAuraSpell, static_cast<uint32>(state.BreakKind), ageMs, state.BreakLeftMs,
              state.BreakMatters ? "mattered" : "wasted", bot->GetHealthPct(), nowMs);
    state.BreakWith = CcBreaker::None;
    state.BreakAuraSpell = 0;
    state.BreakUntilMs = 0;
}

float TacticTrinketMultiplier::GetValue(Action* action)
{
    // G4d-c: one pointer test per action (G4d-b: a map lookup per action evaluation, 1.26 us per bot tick)
    if (!resolved)
        Resolve();

    if (action == nullptr || action != racialAction || !botAI->TacticEnabledHere(TacticId::Trinket))
        return 1.0f;

    return CcBreakAnswer(botAI) == racial ? 1.0f : 0.0f;
}

// The race's one racial break (human, undead, gnome; none for the others) and its action, the instance the engine
// evaluates (the context makes each action once per bot); resolved at the first evaluation
void TacticTrinketMultiplier::Resolve()
{
    resolved = true;
    switch (botAI->GetBot()->getRace())
    {
        case RACE_HUMAN:
            racial = CcBreaker::EveryMan;
            break;
        case RACE_UNDEAD_PLAYER:
            racial = CcBreaker::Forsaken;
            break;
        case RACE_GNOME:
            racial = CcBreaker::EscapeArtist;
            break;
        default:
            racial = CcBreaker::None;
            return;
    }

    racialAction = botAI->GetAiObjectContext()->GetAction(CcBreakerAction(racial));
}

void PvpTrinketStrategy::InitMultipliers(std::vector<Multiplier*>& multipliers)
{
    multipliers.push_back(new TacticTrinketMultiplier(botAI));
}

void TacticTrinketStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    Player* const bot = botAI->GetBot();
    std::vector<NextAction> actions = {NextAction("pvp trinket", PvpTrinketRelevance)};
    for (CcBreaker const breaker : {CcBreaker::EveryMan, CcBreaker::Forsaken, CcBreaker::EscapeArtist})
    {
        uint32 const spellId = breaker == CcBreaker::EveryMan   ? SPELL_EVERY_MAN
                               : breaker == CcBreaker::Forsaken ? SPELL_FORSAKEN
                                                                : SPELL_ESCAPE_ARTIST;
        if (bot->HasSpell(spellId))
            actions.push_back(NextAction(CcBreakerAction(breaker), RacialBreakRelevance));
    }

    triggers.push_back(new TriggerNode("cc matters", actions));
}

bool CcMattersTrigger::IsActive() { return CcBreakAnswer(botAI) != CcBreaker::None; }

// The old tactic's answer where it is on, else the table row's rule has decided (VR5)
bool PvpTrinketAction::isUseful()
{
    // VT17: the trinket is used as an item, past the cast gate
    if (Without::Kinds(botAI) & Without::TRINKET)
        return false;
    if (botAI->TacticEnabledHere(TacticId::Trinket))
        return CcBreakAnswer(botAI) == CcBreaker::Trinket;
    return Live::FightsPlayers(bot) && CcTrinketReady(bot, botAI->GetTactics().GetCcState());
}

bool PvpTrinketAction::Execute(Event /*event*/)
{
    Item* const item = CcWornPvpTrinket(bot);
    if (!item)
        return false;

    // The worn trinket's use on the bot itself through the item-use framework (WI7), caller pvp. Check first: a
    // refused tick writes no row and fails as a refused send did. The states it breaks are allowed by its spell's
    // attributes (ItemUse::Detail::ControlAllowed)
    ItemUse::Request request = ItemUse::Worn(bot, item->GetSlot(), ItemUse::Caller::Pvp);
    request.spellId = SPELL_PVP_TRINKET;
    if (ItemUse::Check(bot, request) != ItemUse::Cause::None)
        return false;

    ItemUse::Use(bot, request);
    // A failed use keeps the cached answer (G5a review: no refresh every tick while it fails; it lives
    // CC_BREAK_REFRESH_MS)
    if (!bot->GetSpellHistory()->HasCooldown(SPELL_PVP_TRINKET) && !bot->HasAura(SPELL_PVP_TRINKET))
        return false;

    botAI->GetTactics().NoteTacticUse(TacticId::Trinket);
    // cc.trinket (then CcNoteBreakCast) while the harness counts; the item use is no PlayerbotAI::CastSpell
    if (botAI->IsPvpTestCounting())
        botAI->CountPvpTestCast(SPELL_PVP_TRINKET, 0, false);
    else
        CcNoteBreakCast(botAI, SPELL_PVP_TRINKET);

    return true;
}
