/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "SurvivalPick.h"

#include <algorithm>
#include <array>
#include <memory>
#include <span>
#include <string>

#include "AiObjectContext.h"
#include "ArenaStart.h"
#include "Battleground.h"
#include "CastSource.h"
#include "GenericSpellActions.h"
#include "ItemUsable.h"
#include "Live.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "SpecRowTrigger.h"
#include "SpecTableStrategy.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "Tune.h"
#include "World.h"

namespace Survival
{
namespace
{
constexpr uint32 PICK_KEPT_MS = 100;  // one bot tick's calls share a pick
constexpr uint32 ARENA_COOLDOWN_MS = 10 * MINUTE * IN_MILLISECONDS;

using AnswerRules::AuraKind;
using AnswerRules::SpellEffect;

// The rules hold the core's ids; they are the same numbers
constexpr bool Same(AuraKind kind, AuraType type) { return static_cast<uint32>(kind) == static_cast<uint32>(type); }
constexpr bool Same(SpellEffect effect, SpellEffects id)
{
    return static_cast<uint32>(effect) == static_cast<uint32>(id);
}
static_assert(AnswerRules::PHYSICAL == SPELL_SCHOOL_MASK_NORMAL && AnswerRules::MAGIC == SPELL_SCHOOL_MASK_MAGIC &&
              AnswerRules::ALL == SPELL_SCHOOL_MASK_ALL);
static_assert(Same(SpellEffect::ApplyAura, SPELL_EFFECT_APPLY_AURA) &&
              Same(SpellEffect::HealthLeech, SPELL_EFFECT_HEALTH_LEECH) && Same(SpellEffect::Heal, SPELL_EFFECT_HEAL) &&
              Same(SpellEffect::HealMaxHealth, SPELL_EFFECT_HEAL_MAX_HEALTH) &&
              Same(SpellEffect::HealPct, SPELL_EFFECT_HEAL_PCT) &&
              Same(SpellEffect::ApplyAreaAuraParty, SPELL_EFFECT_APPLY_AREA_AURA_PARTY));
static_assert(Same(AuraKind::ModConfuse, SPELL_AURA_MOD_CONFUSE) && Same(AuraKind::ModFear, SPELL_AURA_MOD_FEAR) &&
              Same(AuraKind::PeriodicHeal, SPELL_AURA_PERIODIC_HEAL) && Same(AuraKind::ModStun, SPELL_AURA_MOD_STUN) &&
              Same(AuraKind::ObsModHealth, SPELL_AURA_OBS_MOD_HEALTH) &&
              Same(AuraKind::ModPacify, SPELL_AURA_MOD_PACIFY) && Same(AuraKind::ModRoot, SPELL_AURA_MOD_ROOT) &&
              Same(AuraKind::ModSilence, SPELL_AURA_MOD_SILENCE) &&
              Same(AuraKind::ModDecreaseSpeed, SPELL_AURA_MOD_DECREASE_SPEED) &&
              Same(AuraKind::ModIncreaseHealth, SPELL_AURA_MOD_INCREASE_HEALTH) &&
              Same(AuraKind::SchoolImmunity, SPELL_AURA_SCHOOL_IMMUNITY) &&
              Same(AuraKind::ModParryPercent, SPELL_AURA_MOD_PARRY_PERCENT) &&
              Same(AuraKind::ModDodgePercent, SPELL_AURA_MOD_DODGE_PERCENT) &&
              Same(AuraKind::PeriodicLeech, SPELL_AURA_PERIODIC_LEECH) &&
              Same(AuraKind::ModPacifySilence, SPELL_AURA_MOD_PACIFY_SILENCE) &&
              Same(AuraKind::FeignDeath, SPELL_AURA_FEIGN_DEATH) &&
              Same(AuraKind::SchoolAbsorb, SPELL_AURA_SCHOOL_ABSORB) &&
              Same(AuraKind::SplitDamagePct, SPELL_AURA_SPLIT_DAMAGE_PCT) &&
              Same(AuraKind::ModDamagePercentTaken, SPELL_AURA_MOD_DAMAGE_PERCENT_TAKEN) &&
              Same(AuraKind::ManaShield, SPELL_AURA_MANA_SHIELD) &&
              Same(AuraKind::ModAttackerSpellHitChance, SPELL_AURA_MOD_ATTACKER_SPELL_HIT_CHANCE) &&
              Same(AuraKind::DeflectSpells, SPELL_AURA_DEFLECT_SPELLS));

bool OnEnemy(SpellEffectInfo const& effect)
{
    return effect.TargetA.GetCheckType() == TARGET_CHECK_ENEMY || effect.TargetB.GetCheckType() == TARGET_CHECK_ENEMY;
}

// The share of physical damage the class of an enemy deals, as a player knows it
float PhysicalOf(Player const* enemy)
{
    switch (enemy->getClass())
    {
        case CLASS_WARRIOR:
        case CLASS_ROGUE:
        case CLASS_HUNTER:
            return 1.0f;
        case CLASS_DRUID:
            return enemy->IsInFeralForm() ? 1.0f : 0.0f;
        case CLASS_PALADIN:
        case CLASS_DEATH_KNIGHT:
        case CLASS_SHAMAN:
            return 0.5f;
        default:
            return 0.0f;
    }
}

template <typename Read>
void ForPlayersOn(Player const* bot, Read&& read)
{
    for (auto const& [guid, ref] : const_cast<Player*>(bot)->GetCombatManager().GetPvPCombatRefs())
    {
        Unit* const other = ref ? ref->GetOther(bot) : nullptr;
        Player* const enemy = other ? other->ToPlayer() : nullptr;
        if (enemy && enemy->IsAlive() && !enemy->HasUnitState(UNIT_STATE_CONTROLLED) && Live::AimedAt(enemy) == bot)
            read(enemy);
    }
}

// The health a tool gives or absorbs, as a share of the bot's: what its data shows, without the bonus of the gear
float GainShare(Player* bot, SpellInfo const* info)
{
    float const full = static_cast<float>(std::max<uint32>(bot->GetMaxHealth(), 1));
    float gain = 0.0f;
    for (SpellEffectInfo const& effect : info->GetEffects())
    {
        if (!effect.IsEffect() || OnEnemy(effect))
            continue;
        float const amount = static_cast<float>(std::max(0, effect.CalcValue(bot)));
        if (effect.Effect == SPELL_EFFECT_HEAL_MAX_HEALTH)
            gain += 1.0f;
        else if (effect.Effect == SPELL_EFFECT_HEAL_PCT)
            gain += amount / 100.0f;
        else if (effect.Effect == SPELL_EFFECT_HEAL || effect.IsAura(SPELL_AURA_SCHOOL_ABSORB) ||
                 effect.IsAura(SPELL_AURA_MANA_SHIELD))
            gain += amount / full;
    }
    return std::min(gain, 1.0f);
}
}  // namespace

AnswerRules::Tool ToolOf(uint32 spellId)
{
    SpellInfo const* const info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
    if (!info)
        return AnswerRules::Tool{};
    AnswerRules::Facts facts;
    facts.firstRank = sSpellMgr->GetFirstSpellInChain(spellId);
    facts.cooldownMs = std::max(info->RecoveryTime, info->CategoryRecoveryTime);
    facts.channeled = info->IsChanneled();
    facts.casts = info->CalcCastTime() > 0;
    for (std::size_t i = 0; i < facts.effects.size() && i < MAX_SPELL_EFFECTS; ++i)
    {
        SpellEffectInfo const& effect = info->Effects[i];
        facts.effects[i] = AnswerRules::Effect{effect.Effect, static_cast<uint32>(effect.ApplyAuraName),
                                               effect.CalcValue(), effect.MiscValue, OnEnemy(effect)};
    }
    return AnswerRules::ToolOf(facts);
}

float PhysicalShare(PlayerbotAI* botAI, Player* player)
{
    Live::Reading const own = Live::Unhealed(botAI, player);
    if (own.loss.measured)
        return own.loss.physicalShare;
    float physical = 0.0f;
    uint32 count = 0;
    ForPlayersOn(player,
                 [&](Player* enemy)
                 {
                     physical += PhysicalOf(enemy);
                     ++count;
                 });
    return count ? physical / static_cast<float>(count) : 0.5f;
}

bool SmallDefences(PlayerbotAI* botAI)
{
    return botAI->GetBot()->InArena() && Tune::Value(botAI, Tune::Key::DefSees, true);
}

float Protected(Player const* bot, float physicalShare)
{
    constexpr std::array<AuraType, 6> TYPES = {
        SPELL_AURA_SCHOOL_IMMUNITY,   SPELL_AURA_MOD_DAMAGE_PERCENT_TAKEN,      SPELL_AURA_MOD_DODGE_PERCENT,
        SPELL_AURA_MOD_PARRY_PERCENT, SPELL_AURA_MOD_ATTACKER_SPELL_HIT_CHANCE, SPELL_AURA_DEFLECT_SPELLS};
    std::array<AnswerRules::Protection, 16> running;
    std::size_t count = 0;
    for (AuraType const type : TYPES)
        for (AuraEffect const* effect : bot->GetAuraEffectsByType(type))
        {
            if (count == running.size())
                break;
            // a form, a talent or a seal is how the bot always is: no answer to anything
            if (effect->GetBase()->IsPassive() || effect->GetBase()->GetMaxDuration() <= 0)
                continue;
            AnswerRules::Tool const part =
                AnswerRules::Detail::OfEffect(AnswerRules::Effect{SPELL_EFFECT_APPLY_AURA, static_cast<uint32>(type),
                                                                  effect->GetAmount(), effect->GetMiscValue(), false});
            if (part.share > 0.0f)
                running[count++] = AnswerRules::Protection{part.schools, part.share};
        }
    return AnswerRules::TakenAway(std::span<AnswerRules::Protection const>(running.data(), count), physicalShare);
}

uint32 PlayersOn(Player const* bot)
{
    uint32 count = 0;
    ForPlayersOn(bot, [&count](Player*) { ++count; });
    return count;
}

bool Ready(Player* bot, uint32 spellId)
{
    SpellInfo const* const info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
    if (!info || !bot->HasSpell(spellId) || bot->GetSpellHistory()->HasCooldown(spellId))
        return false;
    // The core's arena rule (Spell::CheckCast): no long cooldown there
    if (bot->InArena() && (info->HasAttribute(SPELL_ATTR4_NOT_IN_ARENA_OR_RATED_BATTLEGROUND) ||
                           (info->GetRecoveryTime() >= ARENA_COOLDOWN_MS &&
                            !info->HasAttribute(SPELL_ATTR4_IGNORE_DEFAULT_ARENA_RESTRICTIONS))))
        return false;
    return info->PowerType == POWER_HEALTH || info->PowerType == POWER_RUNE ||
           info->CalcPowerCost(bot, info->GetSchoolMask()) <=
               static_cast<int32>(bot->GetPower(static_cast<Powers>(info->PowerType)));
}

bool KeepsManaForIceBlock(Player* bot)
{
    constexpr uint32 SPELL_ICE_BLOCK = 45438;
    constexpr uint32 SPELL_HYPOTHERMIA = 41425;
    constexpr float LAST_MANA = 15.0f;
    return bot->getClass() == CLASS_MAGE && bot->GetPowerPct(POWER_MANA) < LAST_MANA && Live::FightsPlayers(bot) &&
           !bot->HasAura(SPELL_HYPOTHERMIA) && Ready(bot, SPELL_ICE_BLOCK);
}

float LiveAfter(PlayerbotAI* botAI, uint32 spellId, AnswerRules::Tool const& tool, float physicalShare)
{
    Player* const bot = botAI->GetBot();
    Live::HealedReading const own = Live::Of(botAI, bot);
    SpellInfo const* const info = sSpellMgr->GetSpellInfo(spellId);
    float const health = bot->GetHealthPct() / 100.0f;
    float const loss = own.burstS < LiveRules::NO_LOSS_SECONDS && own.burstS > 0.0f ? health / own.burstS : 0.0f;
    return AnswerRules::LiveAfter(tool, own.liveS, loss, physicalShare, info ? GainShare(bot, info) : 0.0f,
                                  PlayersOn(bot));
}

bool Saves(Player const* bot, AnswerRules::Tool const& tool)
{
    if (!tool.big || !bot->InArena())
        return false;
    Battleground const* const bg = bot->GetBattleground();
    return bg && bg->GetStatus() == STATUS_IN_PROGRESS &&
           AnswerRules::Saves(
               tool, true,
               ArenaSinceGatesMs(bg->GetStartTime(), sWorld->getIntConfig(CONFIG_ARENA_PREP_TIME) * IN_MILLISECONDS));
}

namespace
{
// The use has one filter so far: Flight's
Pick Choose(PlayerbotAI* botAI)
{
    Pick pick;
    SpecTableStrategy* const strategy = SpecTableStrategy::Of(botAI);
    if (!strategy)
        return pick;
    Player* const bot = botAI->GetBot();
    AiObjectContext* const context = botAI->GetAiObjectContext();
    for (std::size_t i = 0; i < strategy->Table().count; ++i)
    {
        spec::Row const& row = strategy->Table().rows[i];
        if (row.kind != spec::Kind::Defensive && !(row.kind == spec::Kind::Heal && row.scope == spec::HealScope::Self))
            continue;
        CastSpellAction* const cast = dynamic_cast<CastSpellAction*>(context->GetAction(std::string(row.action)));
        uint32 const spellId = cast ? context->GetValue<uint32>("spell id", cast->getSpell())->Get() : 0;
        if (!Ready(bot, spellId) || (row.action == "mana shield" && KeepsManaForIceBlock(bot)))
            continue;
        AnswerRules::Tool const tool = ToolOf(spellId);
        if (!tool.instant || tool.stops)
            continue;
        std::string const name = std::string(spec::ROW_TRIGGER) + "::" + spec::RowQualifier(strategy->getName(), i);
        SpecRowTrigger* const due = dynamic_cast<SpecRowTrigger*>(context->GetTrigger(name));
        if (!due || !due->Live())
            continue;
        Unit* const target = tool.kind == AnswerRules::Kind::Control ? cast->GetTarget() : bot;
        CastSourceScope const castSource(botAI, due->getName());
        if (!target || !botAI->CanCastSpell(spellId, target))
            continue;
        pick.source = due->getName();
        pick.spellId = spellId;
        pick.target = target->GetGUID();
        pick.reason = row.action;
        break;
    }
    return pick;
}
}  // namespace

Pick PickFor(PlayerbotAI* botAI, Use /*use*/)
{
    ItemUse::BotUsable* const usable = botAI ? botAI->botUsable.get() : nullptr;
    if (!usable)
        return Pick{};
    uint32 const nowMs = getMSTime();
    if (!usable->flightPick || nowMs - usable->flightPick->atMs >= PICK_KEPT_MS)
    {
        Pick const pick = Choose(botAI);
        usable->flightPick = std::make_shared<Pick>(pick);
        usable->flightPick->atMs = nowMs;
    }
    return *usable->flightPick;
}
}  // namespace Survival
