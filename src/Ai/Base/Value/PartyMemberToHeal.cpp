/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PartyMemberToHeal.h"

#include <algorithm>
#include <array>
#include <limits>
#include <optional>
#include <string_view>

#include "BattlegroundEY.h"
#include "BattlegroundWS.h"
#include "BotTactics.h"
#include "CombatRecord.h"
#include "DefensiveTacticStrategy.h"
#include "GroupClaimsBot.h"
#include "ItemUsable.h"
#include "Live.h"
#include "MemberRowRules.h"
#include "ObjectAccessor.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "ServerFacade.h"
#include "Spell.h"
#include "SpellMgr.h"
#include "SurvivalPick.h"
#include "TacticHooks.h"
#include "TacticIds.h"
#include "Timer.h"
#include "WorldLog.h"

namespace
{
// A heal under way at a unit (CF.266): its caster, its target and its amount
struct HealUnderWay
{
    ObjectGuid caster;
    ObjectGuid target;
    uint32 amount = 0;
    int32 leftMs = 0;  // until it lands
};

// The heals under way the bot sees, collected once per pick: at most one generic cast per group member
struct HealsUnderWay
{
    std::array<HealUnderWay, MAXRAIDSIZE> list{};
    std::size_t count = 0;

    // The sum at a unit, without the casts of `except`
    uint32 At(ObjectGuid target, ObjectGuid except = ObjectGuid::Empty) const
    {
        uint64 sum = 0;
        for (std::size_t i = 0; i < count; ++i)
            if (list[i].target == target && list[i].caster != except)
                sum += list[i].amount;
        return static_cast<uint32>(std::min<uint64>(sum, std::numeric_limits<uint32>::max()));
    }
};

HealRules::Bars ConfigBars()
{
    HealRules::Bars bars;
    bars.critical = static_cast<float>(sPlayerbotAIConfig.CriticalHealth);
    bars.low = static_cast<float>(sPlayerbotAIConfig.LowHealth);
    bars.medium = static_cast<float>(sPlayerbotAIConfig.MediumHealth);
    bars.almostFull = static_cast<float>(sPlayerbotAIConfig.AlmostFullHealth);
    return bars;
}

// A heal effect aimed at the cast's unit target (a chain heal's first target); a HoT or an area heal has none
bool IsDirectHeal(SpellEffectInfo const& effect)
{
    return effect.Effect == SPELL_EFFECT_HEAL &&
           effect.TargetA.GetSelectionCategory() == TARGET_SELECT_CATEGORY_DEFAULT &&
           effect.TargetA.GetReferenceType() == TARGET_REFERENCE_TYPE_TARGET;
}

bool HasDirectHeal(SpellInfo const* info)
{
    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        if (IsDirectHeal(info->Effects[i]))
            return true;
    return false;
}

// The direct heal's amount at its target as the core computes it before the cast: healing done, then taken; no crit
uint32 DirectHealAmount(Unit* caster, SpellInfo const* info, Unit* target)
{
    uint64 amount = 0;
    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
    {
        SpellEffectInfo const& effect = info->Effects[i];
        if (!IsDirectHeal(effect))
            continue;
        uint32 const base = static_cast<uint32>(std::max(0, effect.CalcValue(caster)));
        uint32 const done = caster->SpellHealingBonusDone(target, info, base, HEAL, i);
        amount += target->SpellHealingBonusTaken(caster, info, done, HEAL);
    }
    return static_cast<uint32>(std::min<uint64>(amount, std::numeric_limits<uint32>::max()));
}

// One pass over the group's players on the bot's map (CF.266): each one's generic cast in preparation with a direct
// heal at a unit. Another's cast is missed by the skill's notice draw on its cast key (GroupClaims::Misses, CF15's
// draw); the bot's own is always seen
void CollectHeals(PlayerbotAI* botAI, HealsUnderWay& heals)
{
    Player* const bot = botAI->GetBot();
    uint32 missPercent = 0;
    bool exempt = false;
    bool skillRead = false;
    auto const read = [&](Player* member)
    {
        if (heals.count >= heals.list.size())
            return;
        Spell* const spell = member->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (!spell || spell->getState() != SPELL_STATE_PREPARING)
            return;
        SpellInfo const* const info = spell->GetSpellInfo();
        Unit* const target = botAI->GetUnit(spell->m_targets.GetUnitTargetGUID());
        if (!info || !target || !target->IsInMap(bot) || !HasDirectHeal(info))
            return;
        if (member != bot)
        {
            if (!skillRead)
            {
                missPercent = botAI->GetTactics().GetSkillNoticeMissPercent();
                exempt = botAI->IsSkillExempt();
                skillRead = true;
            }
            GroupClaims::Key const key =
                GroupClaims::CastKey(member->GetGUID().GetRawValue(), info->Id, GroupClaims::CastIdentity(spell));
            if (GroupClaims::Misses(bot->GetGUID().GetCounter(), key, missPercent, exempt))
                return;
        }
        if (uint32 const amount = DirectHealAmount(member, info, target))
            heals.list[heals.count++] = HealUnderWay{member->GetGUID(), target->GetGUID(), amount,
                                                        std::max(0, spell->GetCastTimeRemaining())};
    };

    Group* const group = bot->GetGroup();
    if (!group)
    {
        read(bot);
        return;
    }
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        if (Player* const member = ref->GetSource())
            if (ReachRule::InReach(bot, member))
                read(member);
}

// Seconds to live (CF.267): health over the larger of the damage taken over the window (a bot's player only) and the
// expected loss of the enemies whose victim the unit is
// In a fight with players Live's one figure decides (VR2), without the heals under way: the pick weighs those itself
float TimeToLiveOf(PlayerbotAI* botAI, Unit* unit)
{
    if (Live::FightsPlayers(unit))
        return Live::Of(botAI, unit).burstS;
    float measured = 0.0f;
    if (Player* const player = unit->ToPlayer())
        if (PlayerbotAI* const memberAI = GET_PLAYERBOT_AI(player))
            measured = ItemUse::DamageTakenPerSecond(memberAI);
    float strength = 0.0f;
    for (Unit* const attacker : unit->getAttackers())
        if (attacker && attacker->IsAlive())
            strength +=
                HealRules::AttackerStrength(ItemUse::RankOfUnit(attacker), attacker->GetLevel(), unit->GetLevel());
    return HealRules::TimeToLive(unit->GetHealth(), measured,
                                 HealRules::ExpectedLossPerSecond(strength, unit->GetMaxHealth()));
}

// The flag carrier a healer of the bot's team favours (the bump below Medium); empty elsewhere
ObjectGuid CarrierOf(Player* bot)
{
    Battleground* const bg = bot->GetBattleground();
    if (!bg || bg->GetStatus() != STATUS_IN_PROGRESS || !PlayerbotAI::IsHeal(bot))
        return ObjectGuid::Empty;

    if (BattlegroundWS* const warsong = bg->ToBattlegroundWS())
        return warsong->GetFlagPickerGUID(bg->GetOtherTeamId(bot->GetTeamId()));

    // Its one flag may be with the enemy, who is no member of the group and so never asked about
    BattlegroundEY* const eye = bg->ToBattlegroundEY();
    return eye ? eye->GetFlagPickerGUID() : ObjectGuid::Empty;
}

// The class's probe heal (CF.268): a member the core calls immune to it is skipped; another class has none
SpellInfo const* ProbeHealOf(uint8 playerClass)
{
    constexpr uint32 SPELL_LESSER_HEAL = 2050;
    constexpr uint32 SPELL_HOLY_LIGHT = 635;
    constexpr uint32 SPELL_HEALING_WAVE = 331;
    constexpr uint32 SPELL_HEALING_TOUCH = 5185;
    switch (playerClass)
    {
        case CLASS_PRIEST:
            return sSpellMgr->GetSpellInfo(SPELL_LESSER_HEAL);
        case CLASS_PALADIN:
            return sSpellMgr->GetSpellInfo(SPELL_HOLY_LIGHT);
        case CLASS_SHAMAN:
            return sSpellMgr->GetSpellInfo(SPELL_HEALING_WAVE);
        case CLASS_DRUID:
            return sSpellMgr->GetSpellInfo(SPELL_HEALING_TOUCH);
        default:
            return nullptr;
    }
}

// casttrace only (CF.322): the first bound of PartyMemberToHeal::Check or the probe a member fails, in their order
std::string_view SkipOf(Player* bot, Unit* unit, SpellInfo const* probe)
{
    if (!unit->IsInMap(bot))
        return "map";
    if (unit->IsCharmed())
        return "charmed";
    if (bot->GetDistance2d(unit) >= sPlayerbotAIConfig.HealDistance * 2)
        return "range";
    if (!PartyMemberValue::CastSees(bot, unit))
        return "sight";
    if (probe && unit->IsImmunedToSpell(probe, bot))
        return "immune";
    return "check";
}

// CF.325: what a pick saw of the former draw, the end its row names (seen is the pick's patient)
constexpr std::string_view DRAW_GONE = "gone";        // dead, off the map, no patient, or out of a bound but sight
constexpr std::string_view DRAW_OTHER = "other";      // a patient or another unseen member came first
constexpr std::string_view DRAW_CONTACT = "contact";  // unseen while the healer touches him
constexpr std::string_view DRAW_SEEN = "seen";
constexpr std::string_view DRAW_OVER = "over";  // the bot's fight ended first, whatever became of him (KC32)
}  // namespace

Unit* PartyMemberToHeal::Calculate()
{
    _facts = HealRules::Patient{};
    HealsUnderWay heals;
    CollectHeals(botAI, heals);
    HealRules::Bars const bars = ConfigBars();
    ObjectGuid const carrier = CarrierOf(bot);

    auto const memberOf = [&](Unit* unit, uint32 incoming, bool pet)
    {
        HealRules::Member member;
        member.guid = unit->GetGUID().GetRawValue();
        member.health = unit->GetHealth();
        member.maxHealth = unit->GetMaxHealth();
        member.incoming = incoming;
        member.ttl = TimeToLiveOf(botAI, unit);
        member.distance = bot->GetDistance2d(unit);
        member.carrier = !pet && !carrier.IsEmpty() && unit->GetGUID() == carrier;
        member.pet = pet;
        return member;
    };

    uint32 const nowMs = getMSTime();
    // KC32: a draw is the fight's, for the heal reach is a row of the combat tables; the first pick out of it ends one
    bool const fighting = botAI->GetState() == BOT_STATE_COMBAT;
    Group* group = bot->GetGroup();
    if (!group)
    {
        _facts = HealRules::Classify(memberOf(bot, heals.At(bot->GetGUID()), false), bars);
        NoteDraw(ObjectGuid::Empty, fighting ? DRAW_GONE : DRAW_OVER, nowMs);
        return bot;
    }

    // I-D15 over the members within the bounds: a member is read only when it would come before the best so far,
    // the bounds (sight is the costly test) and the probe's immunity last
    SpellInfo const* const probe = ProbeHealOf(bot->getClass());
    Unit* best = nullptr;
    // casttrace only (CF.322): a member skipped by the bounds or the probe that would have come first, one row each,
    // at most one pick a second
    bool const traceSkips = CombatRecord::Any() && botAI->combatRecord && nowMs >= _skipTraceMs;
    bool skipped = false;
    // CF.324: the most urgent member skipped by sight alone who may draw. Every unseen member who comes before the
    // final patient is tested, so no ray is added
    HealRules::Patient unseen;
    ObjectGuid unseenGuid;
    ObjectGuid const formerDraw = _draw;
    std::string_view formerEnd = DRAW_GONE;
    auto const consider = [&](Unit* unit, bool pet)
    {
        // a priest in the spirit form counts as alive at no health, and no heal gives it any: a holy priest would spend
        // the form on itself
        if (!unit || !unit->IsAlive() || unit->HasSpiritOfRedemptionAura() || !unit->IsInMap(bot))
            return;
        uint32 const incoming = heals.At(unit->GetGUID());
        if (HealRules::PredictedPct(unit->GetHealth(), incoming, unit->GetMaxHealth()) >= 100.0f)
            return;
        HealRules::Patient const patient = HealRules::Classify(memberOf(unit, incoming, pet), bars);
        if (!patient.found)
            return;
        bool const former = !formerDraw.IsEmpty() && unit->GetGUID() == formerDraw;
        if (former)
            formerEnd = DRAW_OTHER;
        if (_facts.found && !HealRules::Before(patient, _facts))
            return;
        bool const inBounds = InBounds(unit);
        bool const sees = inBounds && CastSees(bot, unit);
        bool const immune = inBounds && probe && unit->IsImmunedToSpell(probe, bot);
        if (!sees || immune)
        {
            if (inBounds && !immune)
            {
                if (HealRules::KeepsUnseen(patient, unseen, sPlayerbotAIConfig.ContactDistance))
                {
                    unseen = patient;
                    unseenGuid = unit->GetGUID();
                }
                if (former && patient.distance <= sPlayerbotAIConfig.ContactDistance)
                    formerEnd = DRAW_CONTACT;
            }
            else if (former)
                formerEnd = DRAW_GONE;
            if (traceSkips)
            {
                WorldLog::Decision(
                    bot, WorldLogFormat::DecisionKind::CombatSample, "heal skip", SkipOf(bot, unit, probe),
                    patient.predicted,
                    {{"dist", patient.distance}, {"eff", static_cast<float>(patient.eff)}, {"ttl", patient.ttl}},
                    unit->GetGUID().GetCounter());
                skipped = true;
            }
            return;
        }
        _facts = patient;
        best = unit;
    };
    auto const finish = [&]()
    {
        if (skipped)
            _skipTraceMs = nowMs + 1000;
        if (_facts.found && !formerDraw.IsEmpty() && _facts.guid == formerDraw.GetRawValue())
            formerEnd = DRAW_SEEN;
        bool const draws = _reach && HealRules::Draws(fighting, unseen, _facts, sPlayerbotAIConfig.ContactDistance);
        NoteDraw(draws ? unseenGuid : ObjectGuid::Empty, fighting ? formerEnd : DRAW_OVER, nowMs);
        return best;
    };

    // If focus heal targets strategy is active, only heal those targets
    if (botAI->HasStrategy("focus heal targets", BOT_STATE_COMBAT))
    {
        std::list<ObjectGuid> const focusHealTargets = AI_VALUE(std::list<ObjectGuid>, "focus heal targets");
        for (ObjectGuid const& focusHealTarget : focusHealTargets)
        {
            Player* player = ObjectAccessor::FindPlayer(focusHealTarget);
            if (player && ReachRule::InReach(bot, player) && player->IsInSameGroupWith(bot))
                consider(player, false);
        }
        return finish();
    }

    for (Player* player : ReachRule::MembersInReach(bot))
    {
        if (!player || player->IsGameMaster())
            continue;
        consider(player, false);
        consider(player->GetPet(), true);
        consider(player->GetCharm(), true);
    }
    return finish();
}

void PartyMemberToHeal::NoteDraw(ObjectGuid draw, std::string_view formerEnd, uint32 nowMs)
{
    // a draw the fight's end cut lasted to the fight's last pick: the next pick can come much later (a dead healer)
    uint32 const endMs = formerEnd == DRAW_OVER ? _drawLastMs : nowMs;
    _drawLastMs = nowMs;
    if (draw == _draw)
        return;
    if (!_draw.IsEmpty())
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::HealDraw, "end", formerEnd,
                           static_cast<float>(getMSTimeDiff(_drawStartMs, endMs)) / 1000.0f, {}, _draw.GetCounter());
    _draw = draw;
    _drawStartMs = nowMs;
}

Unit* PartyMemberToHealReach::Calculate()
{
    if (!_heal)
    {
        _heal = dynamic_cast<PartyMemberToHeal*>(context->GetValue<Unit*>("party member to heal"));
        if (!_heal)
            return nullptr;
        _heal->MarkReach();
    }
    Unit* const patient = _heal->Get();
    ObjectGuid const draw = _heal->Draw();
    if (draw.IsEmpty())
        return patient;
    Player* const unit = ObjectAccessor::GetPlayer(*bot, draw);
    return unit ? unit : patient;
}

bool PartyMemberToHeal::PatientCritical(PlayerbotAI* botAI)
{
    if (!PlayerbotAI::IsHeal(botAI->GetBot()))
        return false;
    PartyMemberToHeal* const pick =
        dynamic_cast<PartyMemberToHeal*>(botAI->GetAiObjectContext()->GetValue<Unit*>("party member to heal"));
    return pick && pick->Get() && pick->Facts().eff == HealRules::Tier::Critical;
}

bool PartyMemberToHeal::Heals(SpellInfo const* info)
{
    if (!info)
        return false;
    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
    {
        uint32 const effect = info->Effects[i].Effect;
        if (effect == SPELL_EFFECT_HEAL || effect == SPELL_EFFECT_HEAL_MAX_HEALTH ||
            effect == SPELL_EFFECT_HEAL_MECHANICAL)
            return true;
    }
    return false;
}

LiveRules::Landings PartyMemberToHeal::LandingAt(PlayerbotAI* botAI, Unit* target, ObjectGuid except)
{
    LiveRules::Landings landings;
    HealsUnderWay heals;
    CollectHeals(botAI, heals);
    float const full = static_cast<float>(std::max<uint32>(target->GetMaxHealth(), 1));
    for (std::size_t i = 0; i < heals.count; ++i)
        if (heals.list[i].target == target->GetGUID() && heals.list[i].caster != except)
            landings.Add(LiveRules::Landing{static_cast<float>(heals.list[i].amount) / full,
                                            static_cast<float>(heals.list[i].leftMs) / 1000.0f});
    return landings;
}

Unit* PartyMemberToHeal::WatchedPatient(Spell const* cast)
{
    if (!cast)
        return nullptr;
    SpellInfo const* const info = cast->GetSpellInfo();
    if (!Heals(info))
        return nullptr;
    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
    {
        SpellEffectInfo const& effect = info->Effects[i];
        if (!effect.Effect)
            continue;
        Targets const targetA = effect.TargetA.GetTarget();
        Targets const targetB = effect.TargetB.GetTarget();
        bool const oneA = !targetA || targetA == TARGET_UNIT_TARGET_ALLY ||
                          (targetA == TARGET_UNIT_TARGET_CHAINHEAL_ALLY && effect.ChainTarget <= 1);
        if (!oneA || (targetB && targetB != TARGET_UNIT_TARGET_ALLY))
            return nullptr;
    }
    WorldObject* const caster = cast->GetCaster();
    return caster ? ObjectAccessor::GetUnit(*caster, cast->m_targets.GetUnitTargetGUID()) : nullptr;
}

bool PartyMemberToHeal::HealNotNeeded(PlayerbotAI* botAI, Spell const* cast, Unit* target)
{
    Player* const bot = botAI->GetBot();
    SpellInfo const* const info = cast->GetSpellInfo();
    if (!info || !target)
        return false;
    HealsUnderWay heals;
    CollectHeals(botAI, heals);
    HealRules::StopInput in;
    in.health = target->GetHealth();
    in.maxHealth = target->GetMaxHealth();
    in.othersIncoming = heals.At(target->GetGUID(), bot->GetGUID());
    in.ownAmount = DirectHealAmount(bot, info, target);
    in.ttl = TimeToLiveOf(botAI, target);
    ObjectGuid const carrier = CarrierOf(bot);
    in.carrier = !carrier.IsEmpty() && target->GetGUID() == carrier;
    in.channel = info->IsChanneled();
    return HealRules::StopHeal(in, ConfigBars());
}

bool PartyMemberToHeal::InBounds(Unit* unit) const
{
    // The same Map object (CF.268): the windows and current spells read with the pick are this thread's
    return unit->IsInMap(bot) && !unit->IsCharmed() && bot->GetDistance2d(unit) < sPlayerbotAIConfig.HealDistance * 2;
}

bool PartyMemberToHeal::Check(Unit* player) { return InBounds(player) && CastSees(bot, player); }

Unit* HealerLowMana::Calculate()
{
    Group* group = bot->GetGroup();
    if (!group)
        return nullptr;

    MinValueCalculator calc(100);

    for (Player* player : ReachRule::MembersInReach(bot))
    {
        if (!player || player == bot)
            continue;
        if (player->IsGameMaster() || !player->IsAlive())
            continue;
        if (!PlayerbotAI::IsHeal(player))
            continue;

        float mana = player->GetPowerPct(POWER_MANA);
        if (mana < calc.minValue)
            calc.probe(mana, player);
    }

    return (Unit*)calc.param;
}

// In PvP the Protect tactic owns the pick (DefensivePartnerToProtect, G5d, DT.3). Elsewhere upstream's picker
// answers (#3042): a group member under attack below the health line, never a tank or a flag carrier
Unit* PartyMemberToProtect::Calculate()
{
    if (TacticHooks::ProtectOwnsPick(botAI))
        return DefensivePartnerToProtect(botAI);

    if (!qualifier.empty() && bot->GetGroup())
    {
        if (!spellId)
            spellId = context->GetValue<uint32>("spell id", qualifier);
        if (std::optional<Unit*> const mate = Survival::MateToProtect(botAI, spellId->Get()))
            return *mate;
    }

    Group* group = bot->GetGroup();
    if (!group)
        return nullptr;

    MinValueCalculator calc(MemberRowRules::PROTECT_HEALTH_PCT);

    for (Player* player : ReachRule::MembersInReach(bot))
    {
        if (!player || player == bot)
            continue;
        if (player->IsGameMaster() || !player->IsAlive())
            continue;

        // KC.24: the save scope's unit (MemberRowRules::Protectable, decided by the selftest spec-member)
        float health = player->GetHealthPct();
        MemberRowRules::Member const member{health, !player->getAttackers().empty(), PlayerbotAI::IsTank(player),
                                            player->HasAura(BG_WS_SPELL_WARSONG_FLAG) ||
                                                player->HasAura(BG_WS_SPELL_SILVERWING_FLAG) ||
                                                player->HasAura(BG_EY_NETHERSTORM_FLAG_SPELL)};
        if (health < calc.minValue && MemberRowRules::Protectable(member) && player->IsInMap(bot) && Check(player))
            calc.probe(health, player);
    }

    return static_cast<Unit*>(calc.param);
}
