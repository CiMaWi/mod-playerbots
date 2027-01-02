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
#include "CombatTally.h"
#include "ControlRules.h"
#include "DispelRules.h"
#include "FightListValue.h"
#include "GameTime.h"
#include "Group.h"
#include "MatchTrace.h"
#include "MatchTraceRules.h"
#include "ObjectMgr.h"
#include "Pet.h"
#include "PetCast.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "SharedDefines.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"

namespace GroupClaims
{
static_assert(EFFECT_APPLY_AURA == SPELL_EFFECT_APPLY_AURA && EFFECT_DISPEL == SPELL_EFFECT_DISPEL &&
              EFFECT_INTERRUPT_CAST == SPELL_EFFECT_INTERRUPT_CAST && EFFECT_ATTACK_ME == SPELL_EFFECT_ATTACK_ME);
static_assert(EXTRA_EFFECT == MAX_SPELL_EFFECTS);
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

// A heal by the spell's own effects, at once or over time
bool HealsItself(SpellInfo const* info)
{
    for (SpellEffectInfo const& effect : info->GetEffects())
        if (effect.Effect == SPELL_EFFECT_HEAL || effect.Effect == SPELL_EFFECT_HEAL_MECHANICAL ||
            effect.Effect == SPELL_EFFECT_HEAL_PCT || effect.Effect == SPELL_EFFECT_HEAL_MAX_HEALTH ||
            effect.IsAura(SPELL_AURA_PERIODIC_HEAL))
            return true;
    return false;
}

bool Summons(SpellInfo const* info)
{
    return info->HasEffect(SPELL_EFFECT_SUMMON) || info->HasEffect(SPELL_EFFECT_SUMMON_PET);
}

// A creature no player owns or charms: a fight against it is no fight against a player
bool OwnCreature(Unit const* unit) { return unit->IsCreature() && !unit->IsCharmedOwnedByPlayerOrPlayer(); }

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

    std::size_t count = 0;
    for (GroupReference* ref = group->GetFirstMember(); ref && count < out.size(); ref = ref->next())
    {
        Player* const member = ref->GetSource();
        if (!member || member == bot || !ReachRule::InReach(bot, member))
            continue;
        PlayerbotAI* const memberAI = GET_PLAYERBOT_AI(member);
        if (memberAI && memberAI->groupClaims)
            out[count++] = memberAI->groupClaims.get();
    }
    return count;
}

// The hold's control auras (CF.140 (1)): the claim's control kinds without the silence, which holds nothing
bool HoldAura(std::uint32_t aura) { return IsControlAura(aura) && aura != AURA_MOD_SILENCE; }

// The aura kinds the break tests read (Unit::HasBreakableByDamageCrowdControlAura's five, and Hex's pacify-silence)
ControlRules::AuraKind BreakKind(uint32 aura)
{
    switch (aura)
    {
        case SPELL_AURA_MOD_CONFUSE:
            return ControlRules::AuraKind::Confuse;
        case SPELL_AURA_MOD_FEAR:
            return ControlRules::AuraKind::Fear;
        case SPELL_AURA_MOD_STUN:
            return ControlRules::AuraKind::Stun;
        case SPELL_AURA_MOD_ROOT:
            return ControlRules::AuraKind::Root;
        case SPELL_AURA_TRANSFORM:
            return ControlRules::AuraKind::Transform;
        case SPELL_AURA_MOD_PACIFY_SILENCE:
            return ControlRules::AuraKind::PacifySilence;
        default:
            return ControlRules::AuraKind::Other;
    }
}

std::array<ControlRules::EffectKind, 3> BreakEffects(SpellInfo const* spell)
{
    std::array<ControlRules::EffectKind, 3> effects{};
    for (uint8 i = EFFECT_0; i <= EFFECT_2; ++i)
    {
        SpellEffectInfo const& effect = spell->Effects[i];
        effects[i] = ControlRules::EffectKind{effect.IsAura(), BreakKind(effect.ApplyAuraName)};
    }
    return effects;
}

// The core gives the control auras of such a spell a damage cap (AuraEffect::CalculateAmount: proc flags and no
// triggered spell) and removes them once damage has used it up (HandleBreakableCCAuraProc)
bool HasDamageCap(SpellInfo const* spell) { return spell->ProcFlags && !spell->HasAura(SPELL_AURA_PROC_TRIGGER_SPELL); }

// CF.141 (4): the units with a seen live Control claim of the group's other bots and their break bit, for one reader
// and one world update (one map, one thread: a map thread updates its bots one after another, so one list a thread)
struct ControlSeenUnit
{
    std::uint64_t unit = 0;
    ControlSeen seen;
};

struct ControlSeenList
{
    std::uint64_t reader = 0;
    std::uint32_t stampMs = 0;
    bool built = false;
    std::size_t count = 0;
    std::array<ControlSeenUnit, MAXRAIDSIZE * SLOTS> units{};
};

thread_local ControlSeenList controlSeen;

void GatherControl(PlayerbotAI* botAI, ControlSeenList& list)
{
    list.count = 0;
    std::array<Store const*, MAXRAIDSIZE> others{};
    std::size_t const stores = Others(botAI, others);
    if (!stores)
        return;

    std::uint64_t const reader = botAI->GetBot()->GetGUID().GetCounter();
    uint32 const missPercent = botAI->GetBotSkill().GetSkillNoticeMissPercent();
    bool const exempt = botAI->IsSkillExempt();
    uint32 const nowMs = getMSTime();
    for (std::size_t s = 0; s < stores; ++s)
        others[s]->ForEachLive(Kind::Control, nowMs,
                               [&](Claim const& claim)
                               {
                                   if (Misses(reader, claim.key, missPercent, exempt))
                                       return;
                                   std::size_t i = 0;
                                   while (i < list.count && list.units[i].unit != claim.key.unit)
                                       ++i;
                                   if (i == list.count)
                                   {
                                       if (list.count == list.units.size())
                                           return;
                                       list.units[list.count++] = ControlSeenUnit{claim.key.unit, ControlSeen{}};
                                   }
                                   ControlSeen& seen = list.units[i].seen;
                                   seen.claimed = true;
                                   seen.breaks = seen.breaks || BreaksByDamage(sSpellMgr->GetSpellInfo(claim.spellId));
                               });
}
}  // namespace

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
    if (tool->HasAttribute(SPELL_ATTR7_CAN_CAUSE_INTERRUPT) && OwnCreature(unit))
    {
        SpellInfo const* const extra = sSpellMgr->GetSpellInfo(SPELL_INTERRUPT_NONPLAYER);
        effects[EXTRA_EFFECT] = ExtraInterrupt(true, true, !extra || unit->IsImmunedToSpell(extra, caster));
    }
    return effects;
}

bool ControlLands(SpellInfo const* tool, Unit* unit, Unit const* caster)
{
    if (!tool || !unit)
        return true;

    Effects const effects = ToolEffects(tool, unit, caster);
    bool aimed = false;
    for (uint8 i = EFFECT_0; i <= EFFECT_2; ++i)
    {
        Effect const& e = effects[i];
        if (e.effect != EFFECT_APPLY_AURA || !HoldAura(e.aura) || !Aims(tool->Effects[i]))
            continue;
        if (e.lands)
            return true;
        aimed = true;
    }
    return !aimed;
}

Trap TrapSpellOf(SpellInfo const* spell)
{
    if (!spell)
        return {};
    for (uint8 i = EFFECT_0; i <= EFFECT_2; ++i)
    {
        SpellEffectInfo const& effect = spell->Effects[i];
        if (effect.Effect != SPELL_EFFECT_TRANS_DOOR && effect.Effect != SPELL_EFFECT_SUMMON_OBJECT_WILD &&
            (effect.Effect < SPELL_EFFECT_SUMMON_OBJECT_SLOT1 || effect.Effect > SPELL_EFFECT_SUMMON_OBJECT_SLOT4))
            continue;
        GameObjectTemplate const* const go = sObjectMgr->GetGameObjectTemplate(static_cast<uint32>(effect.MiscValue));
        if (!go || go->type != GAMEOBJECT_TYPE_TRAP)
            continue;
        if (SpellInfo const* const trapSpell = sSpellMgr->GetSpellInfo(go->trap.spellId))
            return Trap{trapSpell, static_cast<float>(go->trap.diameter) / 2.0f};
    }
    return {};
}

bool IsHeal(SpellInfo const* spell)
{
    if (!spell)
        return false;
    if (HealsItself(spell))
        return true;
    for (SpellEffectInfo const& effect : spell->GetEffects())
        if (effect.IsAura(SPELL_AURA_PERIODIC_TRIGGER_SPELL))
            if (SpellInfo const* const tick = sSpellMgr->GetSpellInfo(effect.TriggerSpell); tick && HealsItself(tick))
                return true;
    return false;
}

bool BreaksByDamage(SpellInfo const* spell)
{
    if (!spell)
        return false;
    if (SpellInfo const* const trapSpell = TrapSpellOf(spell).spell)
        spell = trapSpell;

    return ControlRules::ControlBreaks(
        BreakEffects(spell), (spell->AuraInterruptFlags & AURA_INTERRUPT_FLAG_TAKE_DAMAGE) != 0, HasDamageCap(spell));
}

bool CappedHold(SpellInfo const* spell)
{
    return spell && ControlRules::CappedHold(BreakEffects(spell), HasDamageCap(spell));
}

ReliefEffects ReliefOf(SpellInfo const* tool)
{
    ReliefEffects relief;
    if (!tool)
        return relief;
    for (uint8 i = EFFECT_0; i <= EFFECT_2; ++i)
    {
        SpellEffectInfo const& effect = tool->Effects[i];
        if (!effect.IsAura())
            continue;
        relief.stuns = relief.stuns || effect.ApplyAuraName == SPELL_AURA_MOD_STUN;
        relief.roots = relief.roots || effect.ApplyAuraName == SPELL_AURA_MOD_ROOT;
        relief.slows = relief.slows || effect.ApplyAuraName == SPELL_AURA_MOD_DECREASE_SPEED;
    }
    return relief;
}

bool ReliefLands(SpellInfo const* tool, Unit* unit, Unit const* caster)
{
    if (!tool || !unit)
        return true;

    Effects const effects = ToolEffects(tool, unit, caster);
    bool aimed = false;
    for (uint8 i = EFFECT_0; i <= EFFECT_2; ++i)
    {
        Effect const& e = effects[i];
        bool const relief =
            e.aura == SPELL_AURA_MOD_STUN || e.aura == SPELL_AURA_MOD_ROOT || e.aura == SPELL_AURA_MOD_DECREASE_SPEED;
        if (e.effect != SPELL_EFFECT_APPLY_AURA || !relief || !Aims(tool->Effects[i]))
            continue;
        if (e.lands)
            return true;
        aimed = true;
    }
    return !aimed;
}

ControlSeen SeenControl(PlayerbotAI* botAI, Unit const* unit)
{
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !unit || !bot->GetGroup())
        return ControlSeen{};

    ControlSeenList& list = controlSeen;
    std::uint64_t const reader = bot->GetGUID().GetRawValue();
    std::uint32_t const stampMs = static_cast<std::uint32_t>(GameTime::GetGameTimeMS().count());
    if (!list.built || list.reader != reader || list.stampMs != stampMs)
    {
        list.built = true;
        list.reader = reader;
        list.stampMs = stampMs;
        GatherControl(botAI, list);
    }

    std::uint64_t const raw = unit->GetGUID().GetRawValue();
    for (std::size_t i = 0; i < list.count; ++i)
        if (list.units[i].unit == raw)
            return list.units[i].seen;
    return ControlSeen{};
}

bool Silences(SpellInfo const* spell)
{
    return spell && (spell->HasAura(SPELL_AURA_MOD_SILENCE) || spell->HasAura(SPELL_AURA_MOD_PACIFY_SILENCE));
}

bool SeenSilence(PlayerbotAI* botAI, Unit const* unit)
{
    std::array<Store const*, MAXRAIDSIZE> others{};
    std::size_t const count = unit ? Others(botAI, others) : 0;
    return count && SeenSilence(std::span<Store const* const>(others.data(), count), unit->GetGUID().GetRawValue(),
                                botAI->GetBot()->GetGUID().GetCounter(),
                                botAI->GetBotSkill().GetSkillNoticeMissPercent(), botAI->IsSkillExempt(), getMSTime(),
                                [](uint32 spellId) { return Silences(sSpellMgr->GetSpellInfo(spellId)); });
}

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
    press.creature = OwnCreature(target);
    press.effects = ToolEffects(info, target, caster);
    press.cast = ReadRunning(target).cast;
    return press;
}

namespace
{
// A press's claim into its owner's store, made at the first claim
void WriteKey(PlayerbotAI* owner, Key const& key, uint32 spellId, uint32 castMs)
{
    if (!owner || key.kind == Kind::None)
        return;

    if (!owner->groupClaims)
        owner->groupClaims = std::make_unique<Store>();
    uint32 const nowMs = getMSTime();
    // A traced arena keeps a new claim, not the renewal of a live one
    if (MatchTrace::Runs(owner->GetBot()) && !owner->groupClaims->Find(key, nowMs))
        MatchTrace::OnClaim(owner->GetBot(), MatchTraceRules::ClaimIndex(key.kind), ObjectGuid(key.unit), spellId);
    owner->groupClaims->Write(key, spellId, nowMs, castMs);
}
}  // namespace

void Write(PlayerbotAI* owner, Press const& press, uint32 spellId, uint32 castMs)
{
    Key const key = Classify(press);
    WriteKey(owner, key, spellId, castMs);

    // FightStops: a creature's cast the press stops, by its kind
    if (owner && CountsStop(key.kind, press))
    {
        SpellInfo const* const cast = sSpellMgr->GetSpellInfo(press.cast.spell);
        SpellInfo const* const tool = sSpellMgr->GetSpellInfo(spellId);
        if (cast && tool)
            owner->fightTally.NoteStop(
                KindOf(IsHeal(cast), Summons(cast), ControlCast(cast), cast->IsAffectingArea()),
                CombatTally::LongStop(tool->RecoveryTime, tool->CategoryRecoveryTime, press.picked));
    }
}

void WriteControl(PlayerbotAI* owner, Unit const* unit, uint32 spellId, uint32 landsMs)
{
    if (unit)
        WriteKey(owner, UnitKey(Kind::Control, unit->GetGUID().GetRawValue()), spellId,
                 landsMs - std::min(landsMs, CLAIM_MARGIN_MS));
}

bool SeenKey(PlayerbotAI* botAI, Key const& key)
{
    std::array<Store const*, MAXRAIDSIZE> others{};
    std::size_t const count = Others(botAI, others);
    if (!count)
        return false;
    return Seen(std::span<Store const* const>(others.data(), count), key, botAI->GetBot()->GetGUID().GetCounter(),
                botAI->GetBotSkill().GetSkillNoticeMissPercent(), botAI->IsSkillExempt(), getMSTime());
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
                  botAI->GetBot()->GetGUID().GetCounter(), botAI->GetBotSkill().GetSkillNoticeMissPercent(),
                  botAI->IsSkillExempt(), getMSTime());
}

bool SeenDispel(PlayerbotAI* botAI, Unit const* unit, uint32 dispelType)
{
    if (!unit)
        return false;
    std::array<Store const*, MAXRAIDSIZE> others{};
    std::size_t const count = Others(botAI, others);
    if (!count)
        return false;
    auto const removes = [dispelType](Claim const& claim)
    {
        SpellInfo const* const info = sSpellMgr->GetSpellInfo(claim.spellId);
        if (!info)
            return false;
        DispelRules::SpellEffects effects{};
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            effects[i] = DispelRules::SpellEffect{static_cast<std::uint32_t>(info->Effects[i].Effect),
                                                  info->Effects[i].MiscValue};
        return DispelRules::RemovesType(effects, dispelType);
    };
    return SeenWhere(std::span<Store const* const>(others.data(), count), Kind::Dispel, unit->GetGUID().GetRawValue(),
                     botAI->GetBot()->GetGUID().GetCounter(), botAI->GetBotSkill().GetSkillNoticeMissPercent(),
                     botAI->IsSkillExempt(), getMSTime(), removes);
}

bool StopsCast(SpellInfo const* tool, Unit* unit, Unit const* source)
{
    Running const run = ReadRunning(unit);
    return run.spell && Stops(ToolEffects(tool, unit, source), run.cast);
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
    GuidVector const attackers = FightListValue::Fighters(botAI);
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
        if (!StopsCast(tool, unit, source))
            return;
        Running const run = ReadRunning(unit);
        if (!seenRead)
        {
            seenRead = true;
            seen = std::span<Store const* const>(others.data(), Others(botAI, others));
            missPercent = botAI->GetBotSkill().GetSkillNoticeMissPercent();
            exempt = botAI->IsSkillExempt();
            nowMs = getMSTime();
        }

        SpellInfo const* const info = run.spell->GetSpellInfo();
        // By guid, not the spell's target pointer: another unit's cast refreshes that pointer only at its own
        // spell update, so it can point at a unit already removed (MCL6, the census crash)
        Unit* castTarget = botAI->GetUnit(run.spell->m_targets.GetUnitTargetGUID());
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
        c.heal = IsHeal(info);
        c.healTargetPct = static_cast<uint32>(std::clamp(castTarget->GetHealthPct() + 0.5f, 0.0f, 100.0f));
        c.control = castTarget != unit && ControlCast(info) && Ours(bot, castTarget);
        c.summon = Summons(info);
        c.creature = OwnCreature(unit);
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
}  // namespace GroupClaims
