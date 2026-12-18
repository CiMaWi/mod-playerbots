/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GroupClaimsBot.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <span>

#include "AiObjectContext.h"
#include "BotTactics.h"
#include "Group.h"
#include "Pet.h"
#include "PetCast.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "SharedDefines.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"

namespace GroupClaims
{
static_assert(EFFECT_APPLY_AURA == SPELL_EFFECT_APPLY_AURA && EFFECT_DISPEL == SPELL_EFFECT_DISPEL &&
              EFFECT_INTERRUPT_CAST == SPELL_EFFECT_INTERRUPT_CAST && EFFECT_ATTACK_ME == SPELL_EFFECT_ATTACK_ME);
static_assert(AURA_MOD_CONFUSE == SPELL_AURA_MOD_CONFUSE && AURA_MOD_CHARM == SPELL_AURA_MOD_CHARM &&
              AURA_MOD_FEAR == SPELL_AURA_MOD_FEAR && AURA_MOD_TAUNT == SPELL_AURA_MOD_TAUNT &&
              AURA_MOD_STUN == SPELL_AURA_MOD_STUN && AURA_MOD_ROOT == SPELL_AURA_MOD_ROOT &&
              AURA_MOD_SILENCE == SPELL_AURA_MOD_SILENCE);

namespace
{
// At most this many casts weighed by one pick (the bot's target and its attackers in the tool's range)
constexpr std::size_t PICK_MAX = 16;

// The cast a unit runs, as the core holds it (CombatRecord::CastStoppable's reading)
struct Running
{
    Spell* spell = nullptr;
    Cast cast;
    uint32 castMs = 0;
    uint32 leftMs = 0;
};

Running ReadRunning(Unit* unit)
{
    Running out;
    for (CurrentSpellTypes const type : {CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL})
    {
        Spell* const spell = unit->GetCurrentSpell(type);
        SpellInfo const* const info = spell ? spell->GetSpellInfo() : nullptr;
        if (!info)
            continue;
        bool const running = spell->getState() == SPELL_STATE_CASTING ||
                             (spell->getState() == SPELL_STATE_PREPARING && spell->GetCastTime() > 0);
        if (!running)
            continue;

        bool const channel = info->IsChanneled();
        int32 const total = channel ? info->GetDuration() : spell->GetCastTime();
        out.spell = spell;
        out.castMs = static_cast<uint32>(std::max(0, total));
        out.leftMs = static_cast<uint32>(std::max(0, spell->GetCastTimeRemaining()));
        out.cast = Cast{true,
                        channel,
                        info->Id,
                        CastIdentity(spell),
                        info->InterruptFlags,
                        info->ChannelInterruptFlags,
                        static_cast<std::uint32_t>(info->PreventionType),
                        unit->m_spellImmune[IMMUNITY_MECHANIC].count(MECHANIC_INTERRUPT) != 0};
        return out;
    }
    return out;
}

// An effect that reaches the press's unit itself (not an area around it or the caster)
bool Aims(SpellEffectInfo const& effect)
{
    return effect.TargetA.GetSelectionCategory() == TARGET_SELECT_CATEGORY_DEFAULT &&
           effect.TargetA.GetReferenceType() == TARGET_REFERENCE_TYPE_TARGET &&
           effect.TargetA.GetObjectType() == TARGET_OBJECT_TYPE_UNIT;
}

// A spell any of whose effects can make a claim: an interrupt, a dispel, a taunt, a control
bool Claims(SpellInfo const* info)
{
    for (uint8 i = EFFECT_0; i <= EFFECT_2; ++i)
    {
        SpellEffectInfo const& effect = info->Effects[i];
        uint32 const aura = effect.Effect == SPELL_EFFECT_APPLY_AURA ? static_cast<uint32>(effect.ApplyAuraName) : 0;
        if (effect.Effect == SPELL_EFFECT_INTERRUPT_CAST || effect.Effect == SPELL_EFFECT_DISPEL ||
            effect.Effect == SPELL_EFFECT_ATTACK_ME || IsControlAura(aura) || aura == SPELL_AURA_MOD_TAUNT)
            return true;
    }
    return false;
}

// A tool's effects at a unit; one lands where it reaches the unit and the unit is not immune to it or to the spell
Effects ToolEffects(SpellInfo const* tool, Unit* unit, Unit const* caster)
{
    Effects effects{};
    bool const spellImmune = unit->IsImmunedToSpell(tool, caster);
    for (uint8 i = EFFECT_0; i <= EFFECT_2; ++i)
    {
        SpellEffectInfo const& effect = tool->Effects[i];
        effects[i] =
            Effect{static_cast<std::uint32_t>(effect.Effect), static_cast<std::uint32_t>(effect.ApplyAuraName),
                   effect.MiscValue, !spellImmune && Aims(effect) && !unit->IsImmunedToSpellEffect(tool, i, caster)};
    }
    return effects;
}

bool HealCast(SpellInfo const* info)
{
    for (uint8 i = EFFECT_0; i <= EFFECT_2; ++i)
    {
        SpellEffectInfo const& effect = info->Effects[i];
        if (effect.Effect == SPELL_EFFECT_HEAL || effect.Effect == SPELL_EFFECT_HEAL_PCT ||
            effect.Effect == SPELL_EFFECT_HEAL_MAX_HEALTH ||
            (effect.Effect == SPELL_EFFECT_APPLY_AURA && effect.ApplyAuraName == SPELL_AURA_PERIODIC_HEAL))
            return true;
    }
    return false;
}

bool ControlCast(SpellInfo const* info)
{
    for (uint8 i = EFFECT_0; i <= EFFECT_2; ++i)
        if (info->Effects[i].Effect == SPELL_EFFECT_APPLY_AURA && IsControlAura(info->Effects[i].ApplyAuraName))
            return true;
    return false;
}

// One of ours: the bot, a member of its group, or what one of them owns or charms
bool Ours(Player* bot, Unit const* unit)
{
    Player const* const player = unit ? unit->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
    return player && bot->IsInSameRaidWith(player);
}

// The stores of the bot's group's other bots on its map (one map, one thread: no lock); a member with none is skipped
std::size_t Others(PlayerbotAI* botAI, std::array<Store const*, MAXRAIDSIZE>& out)
{
    Player* const bot = botAI->GetBot();
    Group* const group = bot ? bot->GetGroup() : nullptr;
    if (!group)
        return 0;

    Map* const map = bot->FindMap();
    std::size_t count = 0;
    for (GroupReference* ref = group->GetFirstMember(); ref && count < out.size(); ref = ref->next())
    {
        Player* const member = ref->GetSource();
        if (!member || member == bot || !member->IsInWorld() || member->FindMap() != map)
            continue;
        PlayerbotAI* const memberAI = GET_PLAYERBOT_AI(member);
        if (memberAI && memberAI->groupClaims)
            out[count++] = memberAI->groupClaims.get();
    }
    return count;
}
}  // namespace

uint32 CastIdentity(Spell const* cast)
{
    std::uint64_t const address = reinterpret_cast<std::uintptr_t>(cast);
    return static_cast<uint32>(address ^ (address >> 32));
}

Press ReadPress(Unit const* caster, SpellInfo const* info, Unit* target)
{
    Press press;
    if (!caster || !info || !target || !Claims(info))
        return press;

    press.unit = target->GetGUID().GetRawValue();
    press.enemy = caster->IsHostileTo(target);
    press.effects = ToolEffects(info, target, caster);
    press.cast = ReadRunning(target).cast;
    return press;
}

void Write(PlayerbotAI* owner, Press const& press, uint32 spellId, uint32 castMs)
{
    Key const key = Classify(press);
    if (!owner || key.kind == Kind::None)
        return;

    if (!owner->groupClaims)
        owner->groupClaims = std::make_unique<Store>();
    owner->groupClaims->Write(key, spellId, getMSTime(), castMs);
}

bool SeenKey(PlayerbotAI* botAI, Key const& key)
{
    std::array<Store const*, MAXRAIDSIZE> others{};
    std::size_t const count = Others(botAI, others);
    if (!count)
        return false;
    return Seen(std::span<Store const* const>(others.data(), count), key, botAI->GetBot()->GetGUID().GetCounter(),
                botAI->GetTactics().GetSkillNoticeMissPercent(), botAI->IsSkillExempt(), getMSTime());
}

uint32 SeenOnUnit(PlayerbotAI* botAI, Kind kind, Unit const* unit)
{
    if (!unit)
        return 0;
    std::array<Store const*, MAXRAIDSIZE> others{};
    std::size_t const count = Others(botAI, others);
    if (!count)
        return 0;
    return SeenOn(std::span<Store const* const>(others.data(), count), kind, unit->GetGUID().GetRawValue(),
                  botAI->GetBot()->GetGUID().GetCounter(), botAI->GetTactics().GetSkillNoticeMissPercent(),
                  botAI->IsSkillExempt(), getMSTime());
}

Unit* PickCast(PlayerbotAI* botAI, uint32 toolId)
{
    Player* const bot = botAI->GetBot();
    SpellInfo const* const tool = toolId && bot ? sSpellMgr->GetSpellInfo(toolId) : nullptr;
    if (!tool)
        return nullptr;

    // a pet's tool (Spell Lock) reaches from the pet
    Unit* const source = PetCasts(bot, toolId) ? static_cast<Unit*>(bot->GetPet()) : static_cast<Unit*>(bot);
    if (!source)
        return nullptr;

    AiObjectContext* const context = botAI->GetAiObjectContext();
    Unit* const target = context->GetValue<Unit*>("current target")->Get();
    GuidVector const& attackers = context->GetValue<GuidVector>("attackers")->RefGet();
    float const range = std::max(tool->GetMaxRange(false, source), NOMINAL_MELEE_RANGE);

    // the group's claims are read at the first cast the tool stops, not on every check (CF.125, what it costs)
    std::array<Store const*, MAXRAIDSIZE> others{};
    std::span<Store const* const> seen;
    bool seenRead = false;
    std::uint64_t const reader = bot->GetGUID().GetCounter();
    uint32 missPercent = 0;
    bool exempt = false;
    uint32 nowMs = 0;

    std::array<Unit*, PICK_MAX> units{};
    std::array<Candidate, PICK_MAX> casts{};
    std::size_t count = 0;
    auto const consider = [&](Unit* unit)
    {
        if (count >= PICK_MAX || !unit->IsInWorld() || !unit->IsAlive() || !source->IsWithinCombatRange(unit, range))
            return;
        Running const run = ReadRunning(unit);
        if (!run.spell || !Stops(ToolEffects(tool, unit, source), run.cast))
            return;
        if (!seenRead)
        {
            seenRead = true;
            seen = std::span<Store const* const>(others.data(), Others(botAI, others));
            missPercent = botAI->GetTactics().GetSkillNoticeMissPercent();
            exempt = botAI->IsSkillExempt();
            nowMs = getMSTime();
        }

        SpellInfo const* const info = run.spell->GetSpellInfo();
        Unit* castTarget = run.spell->m_targets.GetUnitTarget();
        if (!castTarget)
            castTarget = unit;
        Candidate& c = casts[count];
        c.stoppable = true;
        c.claimed = Seen(seen, CastKey(unit->GetGUID().GetRawValue(), run.cast.spell, run.cast.start), reader,
                         missPercent, exempt, nowMs);
        c.leftMs = run.leftMs;
        c.castMs = run.castMs;
        c.channel = run.cast.channel;
        c.area = info->IsAffectingArea();
        c.heal = HealCast(info);
        c.healTargetPct = static_cast<uint32>(std::clamp(castTarget->GetHealthPct() + 0.5f, 0.0f, 100.0f));
        c.control = castTarget != unit && ControlCast(info) && Ours(bot, castTarget);
        c.botTarget = unit == target;
        units[count++] = unit;
    };

    if (target)
        consider(target);
    for (ObjectGuid const& guid : attackers)
    {
        if (count >= PICK_MAX)
            break;
        Unit* const unit = botAI->GetUnit(guid);
        if (unit && unit != target)
            consider(unit);
    }

    int const best = Pick(std::span<Candidate const>(casts.data(), count), tool->CalcCastTime(source));
    return best < 0 ? nullptr : units[static_cast<std::size_t>(best)];
}

bool StopsUnclaimed(PlayerbotAI* botAI, uint32 toolId, Unit* unit)
{
    Player* const bot = botAI->GetBot();
    SpellInfo const* const tool = toolId && bot && unit ? sSpellMgr->GetSpellInfo(toolId) : nullptr;
    if (!tool || !unit->IsInWorld() || !unit->IsAlive())
        return false;

    Unit* const source = PetCasts(bot, toolId) ? static_cast<Unit*>(bot->GetPet()) : static_cast<Unit*>(bot);
    if (!source)
        return false;

    Running const run = ReadRunning(unit);
    if (!run.spell || !Stops(ToolEffects(tool, unit, source), run.cast))
        return false;

    return !SeenKey(botAI, CastKey(unit->GetGUID().GetRawValue(), run.cast.spell, run.cast.start));
}
}  // namespace GroupClaims
