/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <array>
#include <limits>
#include <memory>
#include <string>

#include "AiObjectContext.h"
#include "Awareness.h"
#include "BotTactics.h"
#include "BreakRules.h"
#include "GenericSpellActions.h"
#include "GroupClaimsBot.h"
#include "ItemUsable.h"
#include "Live.h"
#include "PartyMemberValue.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "SpecTableStrategy.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "SplitMix64.h"
#include "SurvivalPick.h"
#include "Timer.h"
#include "WorldLog.h"

namespace Survival
{
struct HeldBy
{
    uint32 spellId = 0;
    int64 appliedS = 0;
    BreakRules::Reason reason = BreakRules::Reason::Count;  // the last one written
    // the answers the bot has, read again after ANSWERS_MS: a walk over the table's rows
    uint32 readMs = 0;
    Answers answers;
};

namespace
{
constexpr uint32 ANSWERS_MS = 250;
constexpr uint32 SHORT_TOOL_MS = 45000;  // a tool that comes back within this is not saved
constexpr float NO_DEATH_S = LiveRules::NO_LOSS_SECONDS;

constexpr std::array<AuraType, 8> CONTROL_AURAS = {
    SPELL_AURA_MOD_STUN, SPELL_AURA_MOD_FEAR,   SPELL_AURA_MOD_CONFUSE,        SPELL_AURA_MOD_SILENCE,
    SPELL_AURA_MOD_ROOT, SPELL_AURA_MOD_PACIFY, SPELL_AURA_MOD_PACIFY_SILENCE, SPELL_AURA_MOD_DECREASE_SPEED};

constexpr bool OnlyMoves(AuraType type) { return type == SPELL_AURA_MOD_ROOT || type == SPELL_AURA_MOD_DECREASE_SPEED; }

struct Hold
{
    Aura const* aura = nullptr;
    AuraType type = SPELL_AURA_NONE;
    float leftS = 0.0f;
};

float SortedLeft(Hold const& hold) { return hold.leftS < 0.0f ? NO_DEATH_S : hold.leftS; }

// What holds the bot longest among what the tool ends: a loss of control before a root or a slow
Hold LongestHold(Player* bot, uint64 frees)
{
    bool const casts = PlayerbotAI::IsCaster(bot) || PlayerbotAI::IsHeal(bot);
    Hold longest;
    for (AuraType const type : CONTROL_AURAS)
    {
        if ((type == SPELL_AURA_MOD_SILENCE && !casts) || (type == SPELL_AURA_MOD_PACIFY && casts))
            continue;
        for (AuraEffect const* effect : bot->GetAuraEffectsByType(type))
        {
            Aura const* const aura = effect->GetBase();
            if (aura->GetCasterGUID() == bot->GetGUID() ||
                !(effect->GetSpellInfo()->GetEffectMechanicMask(effect->GetEffIndex()) & frees))
                continue;
            int32 const leftMs = aura->GetDuration();
            Hold const hold{aura, type, leftMs < 0 ? -1.0f : static_cast<float>(leftMs) / 1000.0f};
            bool const better = !longest.aura || (OnlyMoves(longest.type) && !OnlyMoves(type)) ||
                                (OnlyMoves(longest.type) == OnlyMoves(type) && SortedLeft(hold) > SortedLeft(longest));
            if (better)
                longest = hold;
        }
    }
    return longest;
}

bool WorksIn(uint32 spellId, AuraType hold)
{
    SpellInfo const* const info = sSpellMgr->GetSpellInfo(spellId);
    if (!info)
        return false;
    switch (hold)
    {
        case SPELL_AURA_MOD_STUN:
            return info->HasAttribute(SPELL_ATTR5_ALLOW_WHILE_STUNNED);
        case SPELL_AURA_MOD_FEAR:
            return info->HasAttribute(SPELL_ATTR5_ALLOW_WHILE_FLEEING);
        case SPELL_AURA_MOD_CONFUSE:
            return info->HasAttribute(SPELL_ATTR5_ALLOW_WHILE_CONFUSED);
        case SPELL_AURA_MOD_SILENCE:
        case SPELL_AURA_MOD_PACIFY_SILENCE:
            return info->PreventionType != SPELL_PREVENTION_TYPE_SILENCE;
        default:
            return true;
    }
}

}  // namespace

Answers ReadyAnswers(PlayerbotAI* botAI, uint32 hold)
{
    Player* const bot = botAI->GetBot();
    Answers held;
    held.selfAnswer = held.mateAnswer = PlayerbotAI::IsHeal(bot);
    SpecTableStrategy* const strategy = SpecTableStrategy::Of(botAI);
    if (!strategy)
        return held;
    float const physicalShare = PhysicalShare(botAI, bot);
    AiObjectContext* const context = botAI->GetAiObjectContext();
    for (std::size_t i = 0; i < strategy->Table().count; ++i)
    {
        spec::Row const& row = strategy->Table().rows[i];
        bool const self =
            row.kind == spec::Kind::Defensive || (row.kind == spec::Kind::Heal && row.scope == spec::HealScope::Self);
        bool const protects = row.kind == spec::Kind::Heal && row.scope == spec::HealScope::Protect;
        bool const mate = row.kind == spec::Kind::Control || row.kind == spec::Kind::Interrupt || protects;
        if (!self && !mate)
            continue;
        CastSpellAction* const cast = dynamic_cast<CastSpellAction*>(context->GetAction(std::string(row.action)));
        uint32 const spellId = cast ? context->GetValue<uint32>("spell id", cast->getSpell())->Get() : 0;
        if (!Ready(bot, spellId))
            continue;
        if (mate)
        {
            held.mateAnswer = true;
            held.mateTool = held.mateTool || protects;
            continue;
        }
        AnswerRules::Tool const tool = ToolOf(spellId);
        if (tool.kind == AnswerRules::Kind::None || !AnswerRules::Fits(tool, physicalShare))
            continue;
        held.selfAnswer = held.selfToolFree = true;
        held.selfTool = held.selfTool || WorksIn(spellId, static_cast<AuraType>(hold));
    }
    return held;
}

namespace
{
// The life of the shortest-lived member the bot could reach from where it stands
float MateLives(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    float least = NO_DEATH_S;
    if (!bot->GetGroup())
        return least;
    for (Player* const member : ReachRule::MembersInReach(bot))
        if (member && member != bot && member->IsAlive() &&
            bot->IsWithinDistInMap(member, sPlayerbotAIConfig.HealDistance) && PartyMemberValue::CastSees(bot, member))
            if (Live::Reading const reading = Live::Of(botAI, member); reading.known)
                least = std::min(least, reading.liveS);
    return least;
}

// A living healer of the enemy's side who can act and whom the bot knows of
bool FreeEnemyHealer(Player* bot)
{
    for (auto const& [guid, ref] : bot->GetCombatManager().GetPvPCombatRefs())
    {
        Unit* const other = ref ? ref->GetOther(bot) : nullptr;
        Player* const enemy = other ? other->ToPlayer() : nullptr;
        if (enemy && enemy->IsAlive() && PlayerbotAI::IsHeal(enemy) && !enemy->HasUnitState(UNIT_STATE_CONTROLLED))
            return true;
    }
    return false;
}

// One draw per hold: how much longer or shorter than it is a bot of less skill takes it for
float Judged(PlayerbotAI* botAI, HeldBy const& held)
{
    if (botAI->IsSkillExempt())
        return 1.0f;
    float const error = static_cast<float>(botAI->GetTactics().GetSkillNoticeMissPercent()) / 100.0f;
    uint64 const seed = SplitMix64((static_cast<uint64>(botAI->GetBot()->GetGUID().GetCounter()) << 32) ^
                                   (static_cast<uint64>(held.appliedS) << 20) ^ held.spellId);
    float const draw = static_cast<float>(seed >> 11) / static_cast<float>(uint64{1} << 53);
    return 1.0f + error * (2.0f * draw - 1.0f);
}
}  // namespace

bool BreaksFree(PlayerbotAI* botAI, uint64 frees, uint32 cooldownMs)
{
    Player* const bot = botAI->GetBot();
    ItemUse::BotUsable* const usable = botAI->botUsable.get();
    if (!usable)
        return false;
    Hold const hold = LongestHold(bot, frees);
    if (!hold.aura)
        return false;

    uint32 const nowMs = getMSTime();
    if (!usable->heldBy)
        usable->heldBy = std::make_shared<HeldBy>();
    HeldBy& held = *usable->heldBy;
    SpellInfo const* const info = hold.aura->GetSpellInfo();
    if (held.spellId != info->Id || held.appliedS != hold.aura->GetApplyTime())
    {
        held = HeldBy{};
        held.spellId = info->Id;
        held.appliedS = hold.aura->GetApplyTime();
    }
    if (!held.readMs || nowMs - held.readMs >= ANSWERS_MS)
    {
        held.answers = ReadyAnswers(botAI, hold.type);
        held.readMs = std::max<uint32>(nowMs, 1);
    }

    AiObjectContext* const context = botAI->GetAiObjectContext();
    BreakRules::Facts facts;
    facts.leftS = hold.leftS;
    facts.movementOnly = OnlyMoves(hold.type);
    facts.endsByHit = !bot->getAttackers().empty() && GroupClaims::BreaksByDamage(info);
    facts.dispelComes = GroupClaims::SeenDispel(botAI, bot, info->Dispel);
    facts.selfLiveS = Live::Of(botAI, bot).liveS;
    facts.selfTool = held.answers.selfTool;
    facts.selfAnswer = held.answers.selfAnswer;
    facts.mateAnswer = held.answers.mateAnswer;
    if (held.answers.mateAnswer && !facts.movementOnly)
        facts.mateLiveS = MateLives(botAI);
    facts.fleeing = Awareness::Moments(botAI).fleeing;
    facts.shortTool = cooldownMs <= SHORT_TOOL_MS;
    Unit* const target = context->GetValue<Unit*>("current target")->Get();
    if (target && target->IsAlive() && target->IsPlayer())
    {
        facts.keptFromTarget = !PlayerbotAI::IsRanged(bot) &&
                               !bot->IsWithinCombatRange(target, sPlayerbotAIConfig.MeleeDistance + CONTACT_DISTANCE);
        facts.targetPct = target->GetHealthPct();
        if (!facts.movementOnly && facts.targetPct < BreakRules::KILL_PCT)
        {
            facts.targetLiveS = Live::Of(botAI, target).burstS;
            facts.targetHealed = PlayerbotAI::IsHeal(bot) || FreeEnemyHealer(bot);
        }
    }
    facts.fightAgeS = static_cast<float>(usable->playerFight.AgeMs(nowMs)) / 1000.0f;
    facts.judged = Judged(botAI, held);

    BreakRules::Reason const reason = BreakRules::Decide(facts);
    if (reason != held.reason)
    {
        held.reason = reason;
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Survive, BreakRules::Breaks(reason) ? "break" : "keep",
                           BreakRules::Word(reason), std::min(facts.selfLiveS, facts.mateLiveS),
                           {{"left", facts.leftS}}, info->Id);
    }
    return BreakRules::Breaks(reason);
}
}  // namespace Survival
