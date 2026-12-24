/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ReactionKeys.h"

#include <algorithm>
#include <initializer_list>

#include "BotEvents.h"
#include "BotSkill.h"
#include "BotTactics.h"
#include "DispelFacts.h"
#include "GameTime.h"
#include "GroupClaimsBot.h"
#include "ObjectAccessor.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SplitMix64.h"
#include "Timer.h"

namespace
{
using SkillReaction::Key;
using SkillReaction::Kind;

Key CastKey(Unit const* caster, Spell* spell, int32 elapsedMs, uint32 nowMs)
{
    return {Kind::Cast, caster->GetGUID().GetRawValue(), spell->GetSpellInfo()->Id,
            nowMs - static_cast<uint32>(std::max(0, elapsedMs)), std::max(1u, GroupClaims::CastIdentity(spell))};
}

uint32 IdentityOf(Aura const* aura)
{
    uint64 const hash = SplitMix64(static_cast<uint64>(reinterpret_cast<std::uintptr_t>(aura)) ^
                                   (static_cast<uint64>(aura->GetApplyTime()) << 32));
    return std::max(1u, static_cast<uint32>(hash));
}

// The start is the timer's: a refreshed aura looks new, its identity (the object and when it was applied) tells that it
// is not. One without an end only knows the second it was applied in
Key AuraKey(Kind kind, uint64 unit, Aura const* aura, uint32 nowMs)
{
    constexpr int64 MaxAgeMs = HOUR * IN_MILLISECONDS;
    int64 const ageMs = aura->GetMaxDuration() > 0
                            ? aura->GetMaxDuration() - aura->GetDuration()
                            : (GameTime::GetGameTime().count() - aura->GetApplyTime()) * IN_MILLISECONDS;
    return {kind, unit, aura->GetSpellInfo()->Id, nowMs - static_cast<uint32>(std::clamp<int64>(ageMs, 0, MaxAgeMs)),
            IdentityOf(aura)};
}

// The aura of these types another unit put on this one that has been there longest
Aura const* OldestOf(Unit const* unit, std::initializer_list<AuraType> types)
{
    Aura const* oldest = nullptr;
    for (AuraType const type : types)
        for (AuraEffect const* const effect : unit->GetAuraEffectsByType(type))
        {
            Aura const* const aura = effect->GetBase();
            if (aura->GetCasterGUID() == unit->GetGUID())
                continue;

            if (!oldest || aura->GetApplyTime() < oldest->GetApplyTime())
                oldest = aura;
        }

    return oldest;
}
}  // namespace

namespace ReactionKeys
{
std::optional<Key> OnCast(Unit const* caster, uint32 nowMs)
{
    if (!caster)
        return std::nullopt;

    Spell* const spell = caster->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    if (spell && spell->getState() == SPELL_STATE_PREPARING && spell->GetCastTime() > 0)
        return CastKey(caster, spell, spell->GetCastTime() - spell->GetCastTimeRemaining(), nowMs);

    Spell* const channel = caster->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
    int32 const durationMs = channel ? channel->GetSpellInfo()->GetDuration() : 0;
    if (channel && channel->getState() == SPELL_STATE_CASTING && durationMs > 0)
        return CastKey(caster, channel, durationMs - channel->GetCastTimeRemaining(), nowMs);

    return std::nullopt;
}

uint32 BarLeftMs(Unit const* caster)
{
    for (CurrentSpellTypes const slot : {CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL})
        if (Spell* const spell = caster ? caster->GetCurrentSpell(slot) : nullptr;
            spell && spell->GetCastTimeRemaining() > 0)
            return static_cast<uint32>(spell->GetCastTimeRemaining());

    return 0;
}

std::optional<Key> OnDispel(PlayerbotAI* botAI, Unit* unit, uint32 dispelMask, uint32 nowMs)
{
    PerfMonitorScope const scope(sPerfMonitor.acquire(PERF_MON_TOTAL, "NaturalReaction::DispelWalk"));
    if (std::optional<Key> const due = DueDispel(botAI, unit, dispelMask, nowMs))
        return due;

    Aura const* const aura = unit ? DispelFacts::WorstAura(botAI, unit, dispelMask) : nullptr;
    if (!aura)
        return std::nullopt;

    return AuraKey(Kind::Aura, unit->GetGUID().GetRawValue(), aura, nowMs);
}

std::optional<Key> DueDispel(PlayerbotAI* botAI, Unit const* unit, uint32 dispelMask, uint32 nowMs)
{
    if (!unit)
        return std::nullopt;

    uint64 const guid = unit->GetGUID().GetRawValue();
    for (SkillReaction::Event const& event : botAI->GetBotSkill().Reactions().GetRing().Events)
    {
        if (event.What.Unit != guid || event.BarGone || !SkillReaction::IsDue(event, Kind::Aura, nowMs))
            continue;

        auto const [first, last] = unit->GetAppliedAuras().equal_range(event.What.Id);
        for (auto it = first; it != last; ++it)
        {
            Aura const* const aura = it->second->GetBase();
            uint32 const type = aura->GetSpellInfo()->Dispel;
            if (!aura->IsRemoved() && type < 32 && (dispelMask & (1u << type)) &&
                IdentityOf(aura) == event.What.Identity)
                return event.What;
        }
    }

    return std::nullopt;
}

std::optional<Key> OnHold(Unit const* unit, bool movementOnly, uint32 nowMs)
{
    if (!unit)
        return std::nullopt;

    Aura const* aura = nullptr;
    if (!movementOnly)
        aura = OldestOf(unit, {SPELL_AURA_MOD_STUN, SPELL_AURA_MOD_FEAR, SPELL_AURA_MOD_CONFUSE, SPELL_AURA_MOD_CHARM,
                               SPELL_AURA_MOD_POSSESS, SPELL_AURA_AOE_CHARM});
    if (!aura)
        aura = OldestOf(unit, {SPELL_AURA_MOD_ROOT});
    if (!aura && !movementOnly)
        aura = OldestOf(unit, {SPELL_AURA_MOD_SILENCE, SPELL_AURA_MOD_PACIFY, SPELL_AURA_MOD_PACIFY_SILENCE});
    if (!aura)
        aura = OldestOf(unit, {SPELL_AURA_MOD_DECREASE_SPEED});
    if (!aura)
        return std::nullopt;

    return AuraKey(Kind::Aura, unit->GetGUID().GetRawValue(), aura, nowMs);
}

Key OnHealth(Unit const* patient, uint32 firstLookMs)
{
    uint32 startMs = firstLookMs;
    if (Player const* const player = patient->ToPlayer())
        if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(const_cast<Player*>(player)))
            if (uint32 const fallMs = botAI->GetBotSkill().Reactions().FallMs())
                startMs = fallMs;

    return {Kind::FriendHealth, patient->GetGUID().GetRawValue(), SkillReaction::HealthBand(patient->GetHealthPct()),
            startMs};
}

bool LookAtAuras(PlayerbotAI* botAI, uint32 nowMs)
{
    return botAI->GetBotSkill().Reactions().FriendAura() || AuraDue(botAI, nowMs);
}

uint32 AuraIntervalMs(PlayerbotAI* botAI, uint32 intervalMs)
{
    return botAI->GetTactics().IsInNaturalTimingCombat() ? std::min(intervalMs, BotEvents::STEP_CHECK_MS) : intervalMs;
}

bool AuraDue(PlayerbotAI* botAI, uint32 nowMs)
{
    BotReactions& reactions = botAI->GetBotSkill().Reactions();
    for (size_t i = 0; i < SkillReaction::RingSize; ++i)
    {
        SkillReaction::Event* const event = reactions.DueEvent(Kind::Aura, nowMs);
        if (!event)
            return false;

        Unit const* const unit = ObjectAccessor::GetUnit(*botAI->GetBot(), ObjectGuid(event->What.Unit));
        if (unit && unit->HasAura(event->What.Id))
            return true;

        reactions.Ended(*event, nowMs, nowMs);
    }

    return false;
}

std::optional<Key> OnGround(Player const* bot, uint32 nowMs)
{
    Aura const* oldest = nullptr;
    for (AuraEffect const* const effect : bot->GetAuraEffectsByType(SPELL_AURA_PERIODIC_DAMAGE))
    {
        Aura const* const aura = effect->GetBase();
        if (aura->GetType() == DYNOBJ_AURA_TYPE && aura->GetMaxDuration() > 0 &&
            (!oldest || aura->GetApplyTime() < oldest->GetApplyTime()))
            oldest = aura;
    }

    if (!oldest)
        return std::nullopt;

    return AuraKey(Kind::Ground, oldest->GetCasterGUID().GetRawValue(), oldest, nowMs);
}
}  // namespace ReactionKeys
