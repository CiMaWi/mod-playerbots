/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PlayerTargetPick.h"

#include <algorithm>
#include <memory>
#include <span>
#include <string>

#include "AiFactory.h"
#include "Battleground.h"
#include "CombatTarget.h"
#include "Group.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "PvpTestCounters.h"
#include "PvpValues.h"
#include "RtiTargetValue.h"
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "SpellInfo.h"
#include "TargetValue.h"
#include "Timer.h"
#include "WorldLog.h"
#include "WorldPvp.h"

namespace
{
using TargetPick::ENEMIES_MAX;
using TargetPick::Sight;
using TargetPick::State;
using TargetRules::Facts;

constexpr uint32 SPELL_WARSONG_FLAG = 23333;
constexpr uint32 SPELL_SILVERWING_FLAG = 23335;
constexpr uint32 SPELL_NETHERSTORM_FLAG = 34976;

State& StateOf(PlayerbotAI* botAI)
{
    if (!botAI->targetPick)
        botAI->targetPick = std::make_unique<State>();
    return *botAI->targetPick;
}

// An aura a player sees on the enemy's frame: no talent, no hidden helper
bool Shown(AuraEffect const* effect)
{
    SpellInfo const* const info = effect->GetSpellInfo();
    return !effect->GetBase()->IsPassive() && !info->HasAttribute(SPELL_ATTR0_DO_NOT_DISPLAY) &&
           !info->HasAttribute(SPELL_ATTR1_NO_AURA_ICON);
}

// How a spec's damage splits into physical and spell damage, and the schools of the latter [E]
void ReadShares(PlayerbotAI* botAI, State& state, uint32 nowMs)
{
    if (state.sharesMs && getMSTimeDiff(state.sharesMs, nowMs) < TargetPick::SHARES_KEEP_MS)
        return;

    state.sharesMs = nowMs;
    Player* const bot = botAI->GetBot();
    uint8 const tab = AiFactory::GetPlayerSpecTab(bot);
    auto const set = [&state](float physical, uint32 magic)
    {
        state.physical = physical;
        state.magic = magic;
    };
    switch (bot->getClass())
    {
        case CLASS_WARRIOR:
            set(1.0f, 0);
            break;
        case CLASS_ROGUE:
            set(0.8f, SPELL_SCHOOL_MASK_NATURE);
            break;
        case CLASS_HUNTER:
            set(0.7f, SPELL_SCHOOL_MASK_ARCANE | SPELL_SCHOOL_MASK_NATURE);
            break;
        case CLASS_PALADIN:
            set(tab == PALADIN_TAB_HOLY ? 0.0f : 0.5f, SPELL_SCHOOL_MASK_HOLY);
            break;
        case CLASS_DEATH_KNIGHT:
            set(tab == DEATH_KNIGHT_TAB_BLOOD ? 0.7f : 0.5f, SPELL_SCHOOL_MASK_FROST | SPELL_SCHOOL_MASK_SHADOW);
            break;
        case CLASS_SHAMAN:
            set(tab == SHAMAN_TAB_ENHANCEMENT ? 0.6f : 0.0f,
                tab == SHAMAN_TAB_ENHANCEMENT ? uint32(SPELL_SCHOOL_MASK_NATURE)
                                              : uint32(SPELL_SCHOOL_MASK_NATURE | SPELL_SCHOOL_MASK_FIRE));
            break;
        case CLASS_DRUID:
            set(tab == DRUID_TAB_FERAL ? 1.0f : 0.0f, SPELL_SCHOOL_MASK_NATURE | SPELL_SCHOOL_MASK_ARCANE);
            break;
        case CLASS_MAGE:
            set(0.0f, tab == MAGE_TAB_ARCANE ? SPELL_SCHOOL_MASK_ARCANE
                      : tab == MAGE_TAB_FIRE ? SPELL_SCHOOL_MASK_FIRE
                                             : SPELL_SCHOOL_MASK_FROST);
            break;
        case CLASS_WARLOCK:
            set(0.0f, tab == WARLOCK_TAB_DESTRUCTION ? uint32(SPELL_SCHOOL_MASK_FIRE | SPELL_SCHOOL_MASK_SHADOW)
                                                     : uint32(SPELL_SCHOOL_MASK_SHADOW));
            break;
        case CLASS_PRIEST:
            set(0.0f, tab == PRIEST_TAB_SHADOW ? SPELL_SCHOOL_MASK_SHADOW : SPELL_SCHOOL_MASK_HOLY);
            break;
        default:
            set(1.0f, 0);
            break;
    }
}

// The share of damage in one of the schools that the unit's shown auras let through: 0 only when none of the schools
// passes, for a bot with two uses the other one
float PassesSchools(Unit const* unit, uint32 schools)
{
    uint32 immune = 0;
    for (AuraType const type : {SPELL_AURA_SCHOOL_IMMUNITY, SPELL_AURA_DAMAGE_IMMUNITY})
        for (AuraEffect const* effect : unit->GetAuraEffectsByType(type))
            if (Shown(effect))
                immune |= static_cast<uint32>(effect->GetMiscValue());

    uint32 const open = schools & ~immune;
    if (!open)
        return 0.0f;

    return unit->GetTotalAuraMultiplier(SPELL_AURA_MOD_DAMAGE_PERCENT_TAKEN, [open](AuraEffect const* effect)
                                        { return (effect->GetMiscValue() & open) == open && Shown(effect); });
}

// The largest shown bonus of a kind, as a share (a dodge, a parry), 0 without one
float ShownShare(Unit const* unit, AuraType type)
{
    int32 most = 0;
    for (AuraEffect const* effect : unit->GetAuraEffectsByType(type))
        if (Shown(effect))
            most = std::max(most, effect->GetAmount());
    return std::min(static_cast<float>(most) / 100.0f, 1.0f);
}

// The share of a spell's hits that a shown aura turns away
float SpellsTurnedAway(Unit const* unit)
{
    int32 most = 0;
    for (AuraEffect const* effect : unit->GetAuraEffectsByType(SPELL_AURA_MOD_ATTACKER_SPELL_HIT_CHANCE))
        if (Shown(effect))
            most = std::max(most, -effect->GetAmount());
    return std::min(static_cast<float>(most) / 100.0f, 1.0f);
}

float PassesOf(PlayerbotAI* botAI, State& state, Unit const* unit, uint32 nowMs)
{
    ReadShares(botAI, state, nowMs);
    float passes = 0.0f;
    if (state.physical > 0.0f)
    {
        float physical = PassesSchools(unit, SPELL_SCHOOL_MASK_NORMAL);
        if (physical > 0.0f && PlayerbotAI::IsMelee(botAI->GetBot()))
            physical *= (1.0f - ShownShare(unit, SPELL_AURA_MOD_DODGE_PERCENT)) *
                        (1.0f - ShownShare(unit, SPELL_AURA_MOD_PARRY_PERCENT));
        passes += state.physical * physical;
    }
    if (state.physical < 1.0f)
    {
        float magic = PassesSchools(unit, state.magic);
        if (magic > 0.0f)
            magic *= 1.0f - SpellsTurnedAway(unit);
        passes += (1.0f - state.physical) * magic;
    }
    return passes;
}

// The enemy's own frame: a shown heal over time, or the cast bar of a heal whose caster has the unit selected (whoever
// has no friend selected heals itself)
bool HealedNow(Unit* unit, std::span<Unit* const> enemies)
{
    for (AuraEffect const* effect : unit->GetAuraEffectsByType(SPELL_AURA_PERIODIC_HEAL))
        if (Shown(effect))
            return true;

    for (Unit* caster : enemies)
    {
        Spell const* const spell = caster->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (!spell || !spell->GetSpellInfo()->HasEffect(SPELL_EFFECT_HEAL))
            continue;
        ObjectGuid const selected = caster->GetTarget();
        bool const friendly = std::any_of(enemies.begin(), enemies.end(),
                                          [selected](Unit* enemy) { return enemy->GetGUID() == selected; });
        if (friendly ? selected == unit->GetGUID() : caster == unit)
            return true;
    }
    return false;
}

// The bot's slot for the unit; a new one takes an empty slot, else the one not seen for longest
Sight& SightOf(State& state, ObjectGuid unit, uint32 nowMs)
{
    auto const age = [nowMs](Sight const& sight) { return sight.unit ? getMSTimeDiff(sight.seenMs, nowMs) : ~0u; };
    Sight* slot = &state.sights[0];
    for (Sight& sight : state.sights)
    {
        if (sight.unit == unit)
            return sight;
        if (age(sight) > age(*slot))
            slot = &sight;
    }
    *slot = Sight{};
    slot->unit = unit;
    return *slot;
}

float ReachSeconds(PlayerbotAI* botAI, Unit* unit)
{
    Player* const bot = botAI->GetBot();
    float gap = 0.0f;
    if (PlayerbotAI::IsMelee(bot))
    {
        if (!bot->IsWithinMeleeRange(unit))
            gap = std::max(0.1f, bot->GetExactDist(unit) - bot->GetMeleeRange(unit));
    }
    else
        gap = std::max(0.0f, bot->GetDistance(unit) - sPlayerbotAIConfig.SpellDistance);
    return gap / std::max(1.0f, bot->GetSpeed(MOVE_RUN));
}

// Whether the icon or an order of the group asks for the unit. Whose mark it is comes with the intents (VG7)
bool Wished(PlayerbotAI* botAI, Unit* unit)
{
    AiObjectContext* const context = botAI->GetAiObjectContext();
    if (context->GetValue<ObjectGuid>("ordered target")->Get() == unit->GetGUID())
        return true;
    Group* const group = botAI->GetBot()->GetGroup();
    if (!group)
        return false;
    int32 const index = RtiTargetValue::GetRtiIndex(context->GetValue<std::string>("rti")->Get());
    return index >= 0 && group->GetTargetIcon(index) == unit->GetGUID();
}

// seen: the caller's list asked sight already
Facts FactsOf(PlayerbotAI* botAI, State& state, Unit* unit, std::span<Unit* const> enemies, bool seen, uint32 nowMs)
{
    Player* const bot = botAI->GetBot();
    Facts facts;
    facts.unit = unit->GetGUID().GetRawValue();
    facts.health = unit->GetHealthPct() / 100.0f;
    facts.reachS = ReachSeconds(botAI, unit);
    facts.stuck = bot->HasUnitState(UNIT_STATE_ROOT) || botAI->HasStrategy("stay", botAI->GetState());

    Sight& sight = SightOf(state, unit->GetGUID(), nowMs);
    if (seen || (bot->CanSeeOrDetect(unit) && bot->IsWithinLOSInMap(unit)))
        sight.seenMs = nowMs;
    facts.unseenMs = sight.seenMs ? getMSTimeDiff(sight.seenMs, nowMs) : TargetRules::SIGHT_GRACE_MS + 1;

    facts.passes = PassesOf(botAI, state, unit, nowMs);
    if (sight.healReadMs != nowMs)
    {
        uint32 const since = sight.healReadMs ? getMSTimeDiff(sight.healReadMs, nowMs) : TargetPick::KEEP_MS;
        sight.healed = TargetRules::HealedShare(sight.healed, HealedNow(unit, enemies), since);
        sight.healReadMs = nowMs;
    }
    facts.healed = sight.healed;
    facts.human = Wished(botAI, unit);
    if (Group* const group = bot->GetGroup())
        facts.moon = group->GetTargetIcon(RtiTargetValue::moonIndex) == unit->GetGUID();
    facts.onBot = unit->GetVictim() == bot || (unit->IsInCombat() && unit->GetTarget() == bot->GetGUID());
    return facts;
}

bool CarriesFlag(Unit const* unit)
{
    return unit->HasAura(SPELL_WARSONG_FLAG) || unit->HasAura(SPELL_SILVERWING_FLAG) ||
           unit->HasAura(SPELL_NETHERSTORM_FLAG);
}

// The carrier goes first while its own trigger holds, as "attack enemy flag carrier" has it: the two never disagree. A
// bot already on a carrier stays with it. VB's objective term replaces this
Unit* CarrierFirst(PlayerbotAI* botAI, Unit* current)
{
    Player* const bot = botAI->GetBot();
    if (!bot->InBattleground() || bot->InArena())
        return nullptr;
    if (current && current->IsPlayer() && CarriesFlag(current))
        return current;
    Battleground const* const battleground = bot->GetBattleground();
    if (!battleground || battleground->GetBgTypeID(true) != BATTLEGROUND_WS)
        return nullptr;
    Unit* const carrier = botAI->GetAiObjectContext()->GetValue<Unit*>("enemy flag carrier")->Get();
    return carrier && CanRespondToWsgCarrier(botAI, carrier) ? carrier : nullptr;
}

struct Candidates
{
    std::vector<Unit*> players;  // the current target last
    bool creatures = false;      // at least one creature is left for today's pickers
    int current = TargetRules::NONE;
    Unit* currentUnit = nullptr;
};

// The enemy players this bot may choose from. The one place that names the list: the open world's (plan VW) replaces
// "attackers" here
Candidates PlayerTargets(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    AiObjectContext* const context = botAI->GetAiObjectContext();
    Candidates candidates;
    Unit* const current = context->GetValue<Unit*>("current target")->Get();
    if (current && current->IsPlayer() && !CombatTarget::DropsHeld(CombatTarget::InvalidCause(botAI, current), false))
        candidates.currentUnit = current;

    bool any = candidates.currentUnit != nullptr;
    GuidVector const attackers = context->GetValue<GuidVector>("attackers")->Get();
    std::vector<Unit*> units;
    for (ObjectGuid const guid : attackers)
    {
        Unit* const unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsAlive() || !unit->IsInWorld())
            continue;
        any = any || unit->IsPlayer();
        if (std::find(units.begin(), units.end(), unit) == units.end())
            units.push_back(unit);
    }
    if (!any)
        return candidates;

    GuidSet const exclusions = GatherStrategyTargetExclusions(botAI, TargetValueExclusionType::DpsTarget);
    for (Unit* unit : units)
    {
        if (exclusions.count(unit->GetGUID()))
            continue;
        if (!unit->IsPlayer())
            candidates.creatures = true;
        else if (unit != candidates.currentUnit && !WorldPvp::LeftAlone(botAI, unit))
            candidates.players.push_back(unit);
    }
    if (candidates.currentUnit && exclusions.count(candidates.currentUnit->GetGUID()))
        candidates.currentUnit = nullptr;

    std::size_t const room = ENEMIES_MAX - (candidates.currentUnit ? 1 : 0);
    if (candidates.players.size() > room)
    {
        std::sort(candidates.players.begin(), candidates.players.end(), [bot](Unit const* left, Unit const* right)
                  { return bot->GetExactDistSq(left) < bot->GetExactDistSq(right); });
        candidates.players.resize(room);
    }
    if (candidates.currentUnit)
    {
        candidates.current = static_cast<int>(candidates.players.size());
        candidates.players.push_back(candidates.currentUnit);
    }
    return candidates;
}

void Decide(PlayerbotAI* botAI, State& state, uint32 nowMs)
{
    state.players = false;
    state.answer = ObjectGuid::Empty;
    state.reason = TargetRules::Reason::Keep;
    state.margin = 0.0f;

    Candidates const candidates = PlayerTargets(botAI);
    if (candidates.players.empty())
        return;

    if (Unit* const carrier = CarrierFirst(botAI, candidates.currentUnit))
    {
        state.players = true;
        state.answer = carrier->GetGUID();
        state.reason = TargetRules::Reason::Better;
        return;
    }

    std::array<Facts, ENEMIES_MAX> facts;
    std::size_t const count = std::min(candidates.players.size(), facts.size());
    bool before = !candidates.creatures;
    for (std::size_t i = 0; i < count; ++i)
    {
        bool const current = static_cast<int>(i) == candidates.current;
        // "attackers" holds only what the bot saw within its last second; the current target is asked itself
        facts[i] = FactsOf(botAI, state, candidates.players[i], candidates.players, !current, nowMs);
        before = before || TargetRules::BeforeCreatures(facts[i], current);
    }
    if (!before)
        return;

    uint32 const heldMs = state.target ? getMSTimeDiff(state.sinceMs, nowMs) : TargetRules::HOLD_MS;
    bool const hadTarget = state.target && getMSTimeDiff(state.lastMs, nowMs) < TargetPick::COMMITMENT_GAP_MS;
    TargetRules::Choice const choice =
        TargetRules::Pick(std::span<Facts const>(facts.data(), count), candidates.current, hadTarget, heldMs);
    state.players = true;
    state.answer = candidates.players[choice.index]->GetGUID();
    state.reason = choice.reason;
    state.margin = choice.margin;
}
}  // namespace

TargetPick::Answer TargetPick::Pick(PlayerbotAI* botAI, GuidSet* exclusions)
{
    State* state = botAI->targetPick.get();
    AiObjectContext* const context = botAI->GetAiObjectContext();
    Unit* const current = context->GetValue<Unit*>("current target")->Get();
    ObjectGuid const currentGuid = current ? current->GetGUID() : ObjectGuid::Empty;
    uint32 const nowMs = getMSTime();

    // Most fights hold no player: then nothing is made and nothing is read but the list
    GuidVector const attackers = context->GetValue<GuidVector>("attackers")->Get();
    bool const any = (current && current->IsPlayer()) ||
                     std::any_of(attackers.begin(), attackers.end(), [](ObjectGuid guid) { return guid.IsPlayer(); });
    if (!any)
        return {};

    if (!state)
        state = &StateOf(botAI);

    Unit* unit = nullptr;
    bool const kept =
        state->answered && state->answerFor == currentGuid && getMSTimeDiff(state->answerMs, nowMs) < KEEP_MS;
    if (kept && state->answer)
        unit = botAI->GetUnit(state->answer);
    if (!kept || (state->answer && (!unit || !unit->IsAlive())))
    {
        Decide(botAI, *state, nowMs);
        state->answered = true;
        state->answerMs = nowMs;
        state->answerFor = currentGuid;
        unit = state->answer ? botAI->GetUnit(state->answer) : nullptr;
        if (current && currentGuid == state->target)
            state->lastMs = nowMs;
    }

    if (!state->players && exclusions)
        for (ObjectGuid const guid : attackers)
            if (guid.IsPlayer())
                exclusions->insert(guid);
    return {state->players, unit};
}

void TargetPick::Order(PlayerbotAI* botAI, std::vector<Unit*>& enemies)
{
    if (enemies.size() < 2)
        return;

    State& state = StateOf(botAI);
    uint32 const nowMs = getMSTime();
    Player* const bot = botAI->GetBot();
    std::sort(enemies.begin(), enemies.end(), [bot](Unit const* left, Unit const* right)
              { return bot->GetExactDistSq(left) < bot->GetExactDistSq(right); });

    // The nearest are weighed, farther ones keep their place behind them
    std::size_t const count = std::min(enemies.size(), ENEMIES_MAX);
    std::vector<std::pair<Facts, Unit*>> weighed;
    weighed.reserve(count);
    std::span<Unit* const> const near(enemies.data(), count);
    for (Unit* unit : near)
        weighed.emplace_back(FactsOf(botAI, state, unit, near, false, nowMs), unit);
    std::sort(weighed.begin(), weighed.end(), [](auto const& left, auto const& right)
              { return TargetRules::Before(left.first, false, right.first, false, {}); });
    for (std::size_t i = 0; i < count; ++i)
        enemies[i] = weighed[i].second;
}

void TargetPick::NoteTarget(PlayerbotAI* botAI, Unit* target)
{
    State* state = botAI->targetPick.get();
    ObjectGuid const guid = target ? target->GetGUID() : ObjectGuid::Empty;
    if (!state)
    {
        if (!target || !target->IsPlayer())
            return;
        state = &StateOf(botAI);
    }
    if (state->target == guid)
        return;

    uint32 const nowMs = getMSTime();
    if (state->target)
    {
        if (state->left == guid && guid && getMSTimeDiff(state->leftMs, nowMs) < RETURN_MS)
            botAI->CountTactic(TacticCounter::TargetReturns);
        state->left = state->target;
        state->leftMs = nowMs;
    }

    uint32 const heldMs = state->target ? getMSTimeDiff(state->sinceMs, nowMs) : 0;
    bool const picked = state->answered && state->answer == guid;
    TargetRules::Reason const reason = picked ? state->reason : TargetRules::Reason::First;
    state->target = target && target->IsPlayer() ? guid : ObjectGuid::Empty;
    state->sinceMs = nowMs;
    state->lastMs = nowMs;
    state->answered = false;
    if (!state->target || !WorldLog::Active())
        return;

    // One row for each enemy player the bot turns to; "other": another rule than the pick chose it (an order, a script)
    WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::Target, "pvp",
                       picked ? TargetRules::ReasonName(reason) : "other", picked ? state->margin : 0.0f,
                       {{"held", static_cast<float>(heldMs) / 1000.0f},
                        {"health", target->GetHealthPct()},
                        {"dist", botAI->GetBot()->GetDistance(target)}},
                       guid.GetCounter());
}

void TargetPick::Sample(PlayerbotAI* botAI, uint32 nowMs)
{
    Unit* const target = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    if (!target || !target->IsPlayer() || !target->IsAlive())
    {
        if (botAI->targetPick)
            botAI->targetPick->sampleMs = 0;
        return;
    }

    State& state = StateOf(botAI);
    uint32 const last = state.sampleMs;
    if (last && getMSTimeDiff(last, nowMs) < KEEP_MS)
        return;
    state.sampleMs = nowMs;
    if (!last)
        return;

    // The enemies' cast bars come from the list the tactics share
    std::vector<Unit*> enemies{target};
    for (ObjectGuid const guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("fight enemies")->Get())
        if (Unit* const unit = botAI->GetUnit(guid))
            if (unit != target)
                enemies.push_back(unit);

    uint32 const passedMs = getMSTimeDiff(last, nowMs);
    Facts const facts = FactsOf(botAI, state, target, enemies, false, nowMs);
    if (!TargetRules::Seen(facts) || (facts.stuck && !TargetRules::InReach(facts)))
        botAI->CountTactic(TacticCounter::TargetIdleMs, passedMs);
    if (facts.passes <= 0.5f)
        botAI->CountTactic(TacticCounter::TargetGuardedMs, passedMs);
    if (facts.healed > 0.5f)
        botAI->CountTactic(TacticCounter::TargetHealedMs, passedMs);
}
