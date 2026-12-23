/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ControlStrategy.h"

#include <algorithm>
#include <atomic>
#include <array>
#include <cmath>
#include <span>
#include <string_view>
#include <vector>

#include "AiFactory.h"
#include "ArenaCc.h"
#include "ArenaCcSpells.h"
#include "Battleground.h"
#include "BotTactics.h"
#include "BotTacticsInternal.h"
#include "CastPayNow.h"
#include "CcState.h"
#include "CombatTarget.h"
#include "ControlAuras.h"
#include "ControlChoice.h"
#include "EnemyPetFacts.h"
#include "EnemyPicture.h"
#include "FocusBasics.h"
#include "GenericSpellActions.h"
#include "Group.h"
#include "GroupClaimsBot.h"
#include "Pet.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PvpTestCounters.h"
#include "ReachRule.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Steering.h"
#include "Timer.h"
#include "Tune.h"

namespace
{
// Below the team plan's mark follow (ACTION_HIGH + 30) and the plan (+ 31), above the rotations: the old "cyclone on
// cc" relevance (42), the highest of the old cc strategies, so a class keeps its CC's rank against heals and
// interrupts. A healer's critical heal (ACTION_CRITICAL_HEAL, 30) still goes first: the trigger holds a healer's CC
// while a teammate is below CriticalHealth (CcHealerNeeded; G4b-a review NOTE 4). A relevance below 30 for healers
// would put the CC under every heal of the rotation, so a healer would never control.
constexpr float TeamCcRelevance = ACTION_HIGH + 22.0f;

// Above "team cc" and the rotations, below the plan's mark follow (+ 30): a held enemy is dropped before the next
// cast at it
constexpr float CcRetargetRelevance = ACTION_HIGH + 28.0f;

// The hold rows' old crowd-control actions (mage, druid, warlock, hunter). The priest's Shackle Undead and the
// paladin's Turn Evil hold by the same rule and are not muted (CF.162); the paladin's Repentance is the tactic's too.
// Other rogue, paladin and priest CC (the plain blind and gouge, sap, hammer of justice, psychic scream, ...) belong to
// class rotations and stay; "team cc" casts them on the CC target.
// G4d fix: Action::getName() is the action's own name, not its creator's name. The CastCrowdControlSpellAction classes
// (CastPolymorphAction, CastCycloneCcAction, CastHibernateCcAction, CastEntanglingRootsCcAction, CastFearOnCcAction,
// CastBanishOnCcAction, CastBlindCcAction, CastGougeCcAction) are named by their spell; the hunter's
// CastScareBeastCcAction (CFK6: named by its spell, as its plain sibling) "scare beast" and CastFreezingTrap (made by
// both "freezing trap" and "freezing trap on cc") "freezing trap".
// The druid's plain CastHibernateAction and CastEntanglingRootsAction (balance, kiting) share the spell names of the cc
// ones but are no CastCrowdControlSpellAction: they stay (CcOldActionName, IsOldCcAction)
constexpr std::array<std::string_view, 9> OldCcSpellActions = {
    "polymorph", "cyclone", "hibernate", "entangling roots", "fear", "banish", "repentance", "blind", "gouge"};
constexpr std::array<std::string_view, 2> OldCcOtherActions = {"scare beast", "freezing trap"};

// Known at the bot's skill (the gate's KnownFrom; full ability knows every tactic), whatever this window's use roll
bool CcKnownAtSkill(PlayerbotAI* botAI)
{
    return (botAI->GetTactics().GetTacticGate().KnownMask & TacticBit(TacticId::Cc)) != 0 ||
           botAI->GetTactics().HasFullSkillAbility();
}

// OwnCc's skill model (G4b-b): below the tactic's known skill the bot does not look for its team's CC (it breaks it);
// above it the own-break window of low skill lets it break it now and then (CcParams::OwnBreakPct, 0 from
// OwnBreakNeverFromSkill)
bool CcBreaksOwnNow(PlayerbotAI* botAI, CcBotState const& state, uint32 nowMs)
{
    bool const known = (botAI->GetTactics().GetTacticGate().KnownMask & TacticBit(TacticId::OwnCc)) != 0 ||
                       botAI->GetTactics().HasFullSkillAbility();
    return !known || CcBreaksOwn(state.Params, botAI->GetBot()->GetGUID().GetCounter(), nowMs);
}

bool CcImmuneAll(Unit const* unit)
{
    return unit->IsImmunedToDamage(SPELL_SCHOOL_MASK_NORMAL) && unit->IsImmunedToDamage(SPELL_SCHOOL_MASK_MAGIC);
}

// G4c-d F1: every school and damage immunity on the unit comes from a cyclone (no bubble or ice block besides), so
// the immunity ends with it; the caller asks only on a unit immune to all (CcImmuneAll)
bool CcImmuneOnlyByCyclone(Unit const* unit)
{
    for (uint32 const kind : {static_cast<uint32>(IMMUNITY_SCHOOL), static_cast<uint32>(IMMUNITY_DAMAGE)})
    {
        for (auto const& [mask, spellId] : unit->m_spellImmune[kind])
        {
            if (!CcFromCyclone(spellId))
                return false;
        }
    }

    return true;
}

// G4c-d review: the bot's real cast time of a row (haste: Icy Veins, gear), not the table's DBC base time
uint32 CcCastMsNow(Player* bot, CcBotState const& state, int8 row)
{
    SpellInfo const* const info = sSpellMgr->GetSpellInfo(state.KnownSpell[row]);
    return info ? info->CalcCastTime(bot) : state.Spells[row].CastMs;
}

// G4c-d F3: the bot's expected delay from a chain's moment to its cast: what it learned of its chains, else the
// reaction model's median at its skill
uint32 CcChainReactMs(PlayerbotAI* botAI, CcBotState const& state)
{
    if (state.ChainReactLearned)
        return state.ChainReactMs;

    return static_cast<uint32>(std::exp(botAI->GetTactics().GetReactionState().Mu) + 0.5f);
}

// The table again when the level or the talents changed (a learned rank, a talent CC) and every CC_TABLE_REFRESH_MS
void CcRefreshTable(Player* bot, CcBotState& state, uint32 nowMs)
{
    uint8 const level = bot->GetLevel();
    uint32 const talentPoints = bot->GetFreeTalentPoints();
    if (state.TableBuilt && state.TableLevel == level && state.TableTalentPoints == talentPoints &&
        FocusBefore(nowMs, state.TableBuiltMs + CC_TABLE_REFRESH_MS))
        return;

    state.KnownMask = BuildCcBotTable(
        bot->getClass(), [bot](uint32 spellId) { return bot->HasSpell(spellId); }, state.KnownSpell, state.Spells);
    state.TableBuilt = true;
    state.TableLevel = level;
    state.TableTalentPoints = talentPoints;
    state.TableBuiltMs = nowMs;
}

// The form test as Spell::CheckCast makes it: an aura may lift it (metamorphosis for the warlock's controls)
bool CcFormTakes(Player const* bot, SpellInfo const* info)
{
    for (AuraEffect const* const ignore : bot->GetAuraEffectsByType(SPELL_AURA_MOD_IGNORE_SHAPESHIFT))
        if (ignore->IsAffectedOnSpell(info))
            return true;

    return info->CheckShapeshift(bot->GetShapeshiftForm()) == SPELL_CAST_OK;
}

// The rows the bot can start now: known, off cooldown, not waiting after a failed cast, a finisher with combo points
// on some target (comboMask; CcComboRowsOn keeps it only with points on the CC target), a spell it can pay now and the
// core takes in the bot's form (CcFormTakes: bash in bear form, maim in cat form; a refused cast would back the row
// off). A druid does not leave the tree of life for a control: measured, it heals less by more than the control is
// worth
CcRowMask CcReadyRows(Player* bot, CcBotState& state, uint32 nowMs, CcRowMask& comboMask)
{
    comboMask = 0;
    if (state.FailedMask && !FocusBefore(nowMs, state.FailedUntilMs))
        state.FailedMask = 0;

    CcRowMask mask = 0;
    for (uint8 index = 0; index < CC_OPTION_COUNT; ++index)
    {
        CcRowMask const bit = CcOptionBit(index);
        if (!(state.KnownMask & bit) || (state.FailedMask & bit) ||
            bot->GetSpellHistory()->HasCooldown(state.KnownSpell[index]))
            continue;

        SpellInfo const* const info = sSpellMgr->GetSpellInfo(state.KnownSpell[index]);
        if (!info || !CcFormTakes(bot, info) || !CanPayNow(bot, info))
            continue;

        if (info->NeedsComboPoints())
        {
            if (!bot->GetComboPoints())
                continue;

            comboMask |= bit;
        }

        mask |= bit;
    }

    return mask;
}

// The finishers stay ready only with combo points on the target (they belong to one target, Unit::GetComboPoints);
// their duration by those points (G4a NOTE 1, G4b-a review NOTE 2)
CcRowMask CcComboRowsOn(Player* bot, CcBotState& state, CcRowMask ready, CcRowMask comboMask, Unit* target)
{
    if (!(ready & comboMask))
        return ready;

    uint8 const points = bot->GetComboPoints(target);
    for (uint8 index = 0; index < CC_OPTION_COUNT; ++index)
    {
        CcRowMask const bit = CcOptionBit(index);
        if (!(ready & comboMask & bit))
            continue;

        SpellInfo const* const info = sSpellMgr->GetSpellInfo(state.KnownSpell[index]);
        if (!points || !info)
        {
            ready &= ~bit;
            continue;
        }

        state.Spells[index].BaseMs = CcComboDurationMs(info->GetDuration(), info->GetMaxDuration(), points);
    }

    return ready;
}

// A healer holds its CC while a teammate on its map (or itself) is below CriticalHealth: the critical heal first
bool CcHealerNeeded(Player* bot)
{
    if (!PlayerbotAI::IsHeal(bot))
        return false;

    float const critical = static_cast<float>(sPlayerbotAIConfig.CriticalHealth);
    Group* const group = bot->GetGroup();
    if (!group)
        return bot->GetHealthPct() < critical;

    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* const member = ref->GetSource();
        if (member && member->IsInMap(bot) && member->IsAlive() && member->GetHealthPct() < critical)
            return true;
    }

    return false;
}

float CcLongestReach(CcBotState const& state, CcRowMask ready)
{
    float reach = 0.0f;
    for (uint8 index = 0; index < CC_OPTION_COUNT; ++index)
    {
        if (!(ready & CcOptionBit(index)))
            continue;

        CcOption const& option = CC_OPTIONS[index];
        reach =
            std::max(reach, option.ReachYards ? static_cast<float>(option.ReachYards) : state.Spells[index].RangeYards);
    }

    return reach;
}

// The rows of CC_OPTIONS a unit may get for its use: the own target only a stun or a horror
CcRowMask CcRowsFor(CcRowMask rows, ControlChoice::Use use)
{
    if (use != ControlChoice::Use::Stay)
        return rows;

    for (uint8 index = 0; index < CC_OPTION_COUNT; ++index)
        if (CC_OPTIONS[index].Kind != CcKind::Stun && CC_OPTIONS[index].Kind != CcKind::Horror)
            rows &= ~CcOptionBit(index);
    return rows;
}

// Without the rows the unit is immune to now (a stun into Bladestorm) and those that need its face while it looks away
// (Gouge): such a cast is refused, and the target would stand in the way of another one
CcRowMask CcRowsThatTake(CcRowMask rows, Player* bot, CcBotState const& state, Unit* unit)
{
    for (uint8 index = 0; index < CC_OPTION_COUNT; ++index)
    {
        if (!(rows & CcOptionBit(index)))
            continue;

        SpellInfo const* const info = sSpellMgr->GetSpellInfo(state.KnownSpell[index]);
        SpellInfo const* const aura = sSpellMgr->GetSpellInfo(state.Spells[index].AuraSpellId);
        if (!info || unit->IsImmunedToSpell(info) || (aura && unit->IsImmunedToSpell(aura)) ||
            (info->HasAttribute(SPELL_ATTR0_CU_REQ_TARGET_FACING_CASTER) &&
             !unit->HasInArc(static_cast<float>(M_PI), bot)))
            rows &= ~CcOptionBit(index);
    }
    return rows;
}

// What PickCc asks about the unit itself
CcPickInput CcInputFor(Player* bot, CcBotState const& state, CcParams const& params, Unit* target, CcRowMask ready,
                       uint32 nowMs)
{
    CcPickInput input;
    input.ReadyMask = ready;
    input.TargetIsPlayer = target->IsPlayer();
    input.DrAsPlayer = target->GetCharmerOrOwnerPlayerOrPlayerItself() != nullptr;
    input.CreatureType = static_cast<uint8>(target->GetCreatureType());
    input.DistanceYards = bot->GetDistance(target);
    input.Stealthed = bot->HasStealthAura();
    input.TargetInCombat = target->IsInCombat();
    input.Rooted = target->HasUnitState(UNIT_STATE_ROOT);
    if (params.DrAware)
        input.Levels = state.Memory.Levels(target->GetGUID().GetRawValue(), nowMs);
    return input;
}

// The bot leaves a row alone for so long, and those that wait already until the later end
void CcWaitRow(CcBotState& state, int8 row, uint32 waitMs)
{
    uint32 const untilMs = getMSTime() + waitMs;
    if (!state.FailedMask || FocusBefore(state.FailedUntilMs, untilMs))
        state.FailedUntilMs = untilMs;
    state.FailedMask |= CcOptionBit(static_cast<uint8>(row));
}

// The control target and what it may get
struct CcTargetPick
{
    Unit* unit = nullptr;
    ControlChoice::Use use = ControlChoice::Use::Any;
    bool onMoon = false;
};

// Trial x1 = 2: what everybody sees keeps the enemy from its interrupt now: no power for it, silenced, its school
// locked, or not in sight
bool CcCannotStop(PlayerbotAI* botAI, Player* bot, Unit* unit)
{
    bool const silenced = unit->HasUnitFlag(UNIT_FLAG_SILENCED);
    uint8 const locked = EnemyPicture::LockedSchools(botAI, unit);
    if (!bot->IsWithinLOSInMap(unit))
        return true;
    switch (unit->getClass())
    {
        case CLASS_ROGUE:
            return unit->GetPower(POWER_ENERGY) < 10;
        case CLASS_WARRIOR:
            return unit->GetPower(POWER_RAGE) < 100;
        case CLASS_DEATH_KNIGHT:
            return silenced || (locked & SPELL_SCHOOL_MASK_FROST) || unit->GetPower(POWER_RUNIC_POWER) < 200;
        case CLASS_SHAMAN:
            return silenced || (locked & SPELL_SCHOOL_MASK_NATURE);
        case CLASS_MAGE:
            return silenced || (locked & SPELL_SCHOOL_MASK_ARCANE);
        case CLASS_PRIEST:
            return silenced || (locked & SPELL_SCHOOL_MASK_SHADOW);
        default:
            return false;
    }
}

// An enemy player that is not held and may have an interrupt ready, as far as the bot knows, is near enough for it
bool CcCastStopped(PlayerbotAI* botAI, Player* bot)
{
    for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("fight enemies")->Get())
    {
        Unit* const unit = botAI->GetUnit(guid);
        if (unit && unit->IsPlayer() && unit->IsInMap(bot) && unit->IsAlive() &&
            bot->GetDistance(unit) <= ControlChoice::InterruptYards(unit->getClass()) && !CcUnitControlled(unit) &&
            EnemyPicture::Foresee(botAI, unit, {EnemyPictureRules::Interrupt, 0}).chance >=
                EnemyPictureRules::Chance::Expected &&
            !(Tune::Value(botAI, Tune::Key::Try1, 1.0f) >= 2.0f && CcCannotStop(botAI, bot, unit)))
            return true;
    }
    return false;
}

// Trial x13: without the rows whose cooldown is at least so many seconds, but while an enemy that is no healer and
// that the bot's side attacks is at or below half health, or one of the bot's side is at or below 40 %
CcRowMask CcKeepLong(PlayerbotAI* botAI, Player* bot, CcBotState const& state, CcRowMask rows, float seconds)
{
    CcRowMask longs = 0;
    for (uint8 row = 0; row < CC_OPTION_COUNT; ++row)
        if (rows & CcOptionBit(row))
            if (SpellInfo const* const info = sSpellMgr->GetSpellInfo(state.KnownSpell[row]);
                info && std::max(info->RecoveryTime, info->CategoryRecoveryTime) >= seconds * 1000.0f)
                longs |= CcOptionBit(row);
    if (!longs)
        return rows;

    std::vector<Player*> const mates = ReachRule::MembersInReach(bot);
    if (bot->GetHealthPct() <= 40.0f ||
        std::any_of(mates.begin(), mates.end(), [](Player* mate) { return mate->IsAlive() && mate->GetHealthPct() <= 40.0f; }))
        return rows;
    Unit* const current = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("fight enemies")->Get())
    {
        Unit* const unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsPlayer() || !unit->IsAlive() || unit->GetHealthPct() > 50.0f ||
            EnemyPicture::StyleOf(botAI, unit) == EnemyPictureRules::Style::Healer)
            continue;
        if (unit == current ||
            std::any_of(mates.begin(), mates.end(), [guid](Player* mate) { return mate->GetTarget() == guid; }))
            return rows;
    }
    return rows & ~longs;
}

// Of the rows those without a cast time now
CcRowMask CcInstantRows(Player* bot, CcBotState const& state, CcRowMask rows)
{
    for (uint8 row = 0; row < CC_OPTION_COUNT; ++row)
        if ((rows & CcOptionBit(row)) && CcCastMsNow(bot, state, static_cast<int8>(row)))
            rows &= ~CcOptionBit(row);
    return rows;
}

// Trial x6: 1 a pet gets only the rows no player can get (Banish, Scare Beast, Hibernate), 2 every row
CcRowMask CcPetRows(PlayerbotAI* botAI, CcRowMask rows, Unit* unit)
{
    if (unit->IsPlayer() || Tune::Value(botAI, Tune::Key::Try6, 0.0f) != 1.0f)
        return rows;
    for (uint8 index = 0; index < CC_OPTION_COUNT; ++index)
        if (CC_OPTIONS[index].UsableOnPlayers)
            rows &= ~CcOptionBit(index);
    return rows;
}

// Trial diagnosis: with an attacked enemy at or below 45 % and a healer of its side free, what each bot could do about
// that healer, once a second and bot
enum class HealerWhy : uint8
{
    NoRow,
    Breakable,
    Reach,
    Diminished,
    Immune,
    Sight,
    Claimed,
    Lands,
    Count
};

void CcHealerWhy(PlayerbotAI* botAI, Player* bot, CcBotState& state, CcParams const& params, CcRowMask comboMask,
                 uint32 nowMs, std::vector<Unit*> const& units, std::vector<ControlChoice::Enemy> const& enemies)
{
    static std::array<std::atomic<uint32>, static_cast<std::size_t>(HealerWhy::Count)> counts{};
    static std::atomic<uint32> asked{0};
    if ((nowMs / 250) % 4 != 0)
        return;
    bool const falling = std::any_of(enemies.begin(), enemies.end(), [](ControlChoice::Enemy const& e)
                                     { return e.attacked && !e.healer && e.healthPct <= 45; });
    if (!falling)
        return;

    HealerWhy best = HealerWhy::Count;
    for (std::size_t i = 0; i < units.size(); ++i)
    {
        if (!enemies[i].healer || enemies[i].petWorth > 0.0f || enemies[i].held)
            continue;
        HealerWhy why = HealerWhy::Lands;
        CcRowMask const usable = CcComboRowsOn(bot, state, state.ReadyMask, comboMask, units[i]);
        CcRowMask const rows = CcRowsThatTake(usable, bot, state, units[i]);
        CcPickInput input = CcInputFor(bot, state, params, units[i], usable, nowMs);
        input.DistanceYards = 0.0f;
        input.Levels = {};
        auto const none = [&] { return PickCc(input, state.Spells, params) == CC_NO_ROW; };
        if (none())
            why = HealerWhy::NoRow;
        else if (input.TeamDotOn = enemies[i].mateOn || enemies[i].teamDot; none())
            why = HealerWhy::Breakable;
        else if (input.DistanceYards = bot->GetDistance(units[i]); none())
            why = HealerWhy::Reach;
        else if (input.Levels = state.Memory.Levels(units[i]->GetGUID().GetRawValue(), nowMs); none())
            why = HealerWhy::Diminished;
        else if (input.ReadyMask = rows; !rows || CcImmuneAll(units[i]) || none())
            why = HealerWhy::Immune;
        else if (!Steering::SeesToAct(bot, units[i]))
            why = HealerWhy::Sight;
        else if (enemies[i].claimed)
            why = HealerWhy::Claimed;
        if (best == HealerWhy::Count || why > best)
            best = why;
    }
    if (best == HealerWhy::Count)
        return;
    ++counts[static_cast<std::size_t>(best)];
    if (++asked % 500 == 0)
        LOG_INFO("playerbots", "healer why: no row {} breakable {} reach {} diminished {} immune {} sight {} claimed {} "
                 "lands {}", counts[0].load(), counts[1].load(), counts[2].load(), counts[3].load(), counts[4].load(),
                 counts[5].load(), counts[6].load(), counts[7].load());
}

// The enemy player ControlChoice.h picks among "fight enemies", by what the bot sees of them. A target other than the
// bot's own is kept CC_TARGET_KEEP_MS
CcTargetPick CcChooseTarget(PlayerbotAI* botAI, Player* bot, CcBotState& state, CcParams const& params,
                            CcRowMask comboMask, uint32 nowMs)
{
    Group* const group = bot->GetGroup();
    ObjectGuid const skull = group ? group->GetTargetIcon(FOCUS_ICON_SKULL) : ObjectGuid::Empty;
    Unit* const current = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    // A rogue's combo points decide between a stun and damage: that is a rule of its class (class matchups)
    bool const stunsOwn = bot->getClass() != CLASS_ROGUE && Tune::Value(botAI, Tune::Key::CcStun, true);
    bool const sparesDamaged = botAI->TacticEnabledHere(TacticId::OwnCc) && !CcBreaksOwnNow(botAI, state, nowMs);
    std::vector<Player*> const mates = ReachRule::MembersInReach(bot);

    std::vector<Unit*> units;
    std::vector<ControlChoice::Enemy> enemies;
    std::size_t kept = ControlChoice::Choice::NONE;
    for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("fight enemies")->Get())
    {
        Unit* const unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsPlayer() || !unit->IsInMap(bot) || !unit->IsAlive())
            continue;

        EnemyPictureRules::Style const style = EnemyPicture::StyleOf(botAI, unit);
        ControlChoice::Enemy enemy;
        enemy.healer = style == EnemyPictureRules::Style::Healer;
        enemy.ranged = style == EnemyPictureRules::Style::Ranged;
        enemy.casting = EnemyPicture::RunningCast(botAI, unit).info != nullptr;
        enemy.ownTarget = unit == current;
        for (Player* const mate : mates)
            enemy.mateOn = enemy.mateOn || (sparesDamaged && mate != bot && mate->GetTarget() == guid);
        enemy.teamDot = sparesDamaged && CcTeamDotOn(unit, bot);
        enemy.held = CcUnitControlled(unit);
        enemy.claimed = GroupClaims::SeenControl(botAI, unit).claimed || CcTeamCastingCcAt(bot, guid);
        enemy.leftAlone = enemy.ownTarget ? !stunsOwn : guid == skull;
        enemy.healthPct = static_cast<uint8>(unit->GetHealthPct());
        enemy.attacked = enemy.ownTarget || std::any_of(mates.begin(), mates.end(), [&](Player* mate)
                                                        { return mate != bot && mate->GetTarget() == guid; });
        if (Tune::Value(botAI, Tune::Key::Try3, 0.0f) > 0.0f)
        {
            EnemyPictureRules::Back const back =
                EnemyPicture::BackOf(botAI, unit, EnemyPictureRules::BreakControl);
            enemy.spent = back.known && back.earliestMs > 10000;
        }
        // Trial x10: an enemy worth less is left alone
        if (!enemy.ownTarget && ControlChoice::WorthOf(enemy, false) < Tune::Value(botAI, Tune::Key::Try10, 0.0f))
            enemy.leftAlone = true;
        if (guid == state.CcTarget && FocusBefore(nowMs, state.CcTargetUntilMs))
            kept = enemies.size();
        units.push_back(unit);
        enemies.push_back(enemy);

        Unit* const pet = Tune::Value(botAI, Tune::Key::Try6, 0.0f) > 0.0f ? unit->ToPlayer()->GetGuardianPet() : nullptr;
        if (!pet || !pet->IsInMap(bot) || !pet->IsAlive() || !bot->IsValidAttackTarget(pet))
            continue;

        ControlChoice::Enemy held;
        held.petWorth = EnemyPetRules::ControlWorth(EnemyPetFacts::Of(bot, pet));
        if (held.petWorth <= 0.0f || pet == current)
            continue;
        held.teamDot = sparesDamaged && CcTeamDotOn(pet, bot);
        held.held = CcUnitControlled(pet);
        held.claimed = CcTeamCastingCcAt(bot, pet->GetGUID());
        if (pet->GetGUID() == state.CcTarget && FocusBefore(nowMs, state.CcTargetUntilMs))
            kept = enemies.size();
        units.push_back(pet);
        enemies.push_back(held);
    }

    CcHealerWhy(botAI, bot, state, params, comboMask, nowMs, units, enemies);
    auto const lands = [&](std::size_t index, ControlChoice::Use use)
    {
        Unit* const unit = units[index];
        CcRowMask const usable = CcRowsFor(CcComboRowsOn(bot, state, state.ReadyMask, comboMask, unit), use);
        CcRowMask const rows = CcPetRows(botAI, CcRowsThatTake(usable, bot, state, unit), unit);
        if (!rows || CcImmuneAll(unit))
            return false;

        CcPickInput input = CcInputFor(bot, state, params, unit, rows, nowMs);
        input.TeamDotOn = use == ControlChoice::Use::Solid;
        return PickCc(input, state.Spells, params) != CC_NO_ROW && Steering::SeesToAct(bot, unit);
    };
    // Trial x4: a healer that the team holds: the next control of another group goes on it as this one ends. 1: the bot
    // looks at it for the last second only; 2: it keeps what lands there for as long as the hold lasts, at most 4 s
    if (float const extend = Tune::Value(botAI, Tune::Key::Try4, 0.0f); extend > 0.0f)
        for (std::size_t i = 0; i < units.size(); ++i)
        {
            uint32 leftMs = 0;
            uint32 elapsedMs = 0;
            uint8 group = 0;
            if (!enemies[i].healer || !enemies[i].held || enemies[i].claimed ||
                !CcTeamControlAura(units[i], bot, leftMs, elapsedMs, group) || leftMs > (extend >= 2.0f ? 4000u : 1000u))
                continue;
            ControlChoice::Use const use = enemies[i].mateOn || enemies[i].teamDot || enemies[i].ownTarget
                                               ? ControlChoice::Use::Solid
                                               : ControlChoice::Use::Any;
            CcRowMask const usable = CcComboRowsOn(bot, state, state.ReadyMask, comboMask, units[i]);
            CcPickInput input = CcInputFor(bot, state, params, units[i], usable, nowMs);
            input.TeamDotOn = use == ControlChoice::Use::Solid;
            input.ControlOnly = true;
            input.ActiveGroup = group;
            if (PickCc(input, state.Spells, params) != CC_NO_ROW && Steering::SeesToAct(bot, units[i]))
                return CcTargetPick{units[i], use, false};
        }
    ControlChoice::Weights weights;
    weights.spent = Tune::Value(botAI, Tune::Key::Try3, 0.0f);
    weights.healerFirstPct = Tune::Value(botAI, Tune::Key::Try2, 0.0f);
    ControlChoice::Choice const choice = ControlChoice::Choose(enemies, kept, lands, weights);
    if (choice.job == ControlChoice::Job::Kill)
    {
        if (state.CcTarget == units[choice.index]->GetGUID())
            state.CcTarget = ObjectGuid::Empty;
    }
    else if (choice.index != kept || kept == ControlChoice::Choice::NONE)
    {
        state.CcTarget = ObjectGuid::Empty;
        if (choice.index != ControlChoice::Choice::NONE)
        {
            state.CcTarget = units[choice.index]->GetGUID();
            state.CcTargetUntilMs = nowMs + CC_TARGET_KEEP_MS;
        }
    }
    if (choice.index == ControlChoice::Choice::NONE)
        return {};
    return CcTargetPick{units[choice.index], ControlChoice::UseOf(enemies[choice.index]), false};
}

// The team's CC target of the plan: the moon in an arena (DT.1: the group's icon). False without one; a moon that is
// set but out of reach is true with no unit
bool CcMoonTarget(PlayerbotAI* botAI, Player* bot, CcTargetPick& pick)
{
    Group* const group = bot->GetGroup();
    if (!group || botAI->GetTacticContext() != TacticContext::Arena)
        return false;

    ObjectGuid const moon = group->GetTargetIcon(FOCUS_ICON_MOON);
    if (moon.IsEmpty())
        return false;

    Unit* const unit = botAI->GetUnit(moon);
    pick.onMoon = unit && unit->IsInMap(bot) && unit->IsAlive() && bot->IsValidAttackTarget(unit);
    pick.unit = pick.onMoon ? unit : nullptr;
    return true;
}

// cc.choice 0: the strongest enemy (highest max health, a player or player-controlled) of "fight enemies" within the
// longest ready reach other than the bot's own target and the skull, kept CC_TARGET_KEEP_MS
Unit* CcStrongestTarget(PlayerbotAI* botAI, Player* bot, CcBotState& state, uint32 nowMs, float reach)
{
    Group* const group = bot->GetGroup();
    ObjectGuid const skull = group ? group->GetTargetIcon(FOCUS_ICON_SKULL) : ObjectGuid::Empty;
    Unit* const current = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    ObjectGuid const own = current ? current->GetGUID() : ObjectGuid::Empty;
    if (!state.CcTarget.IsEmpty() && FocusBefore(nowMs, state.CcTargetUntilMs) && state.CcTarget != own &&
        state.CcTarget != skull)
    {
        Unit* const kept = botAI->GetUnit(state.CcTarget);
        if (kept && kept->IsInMap(bot) && kept->IsAlive())
            return kept;
    }

    state.CcTarget = ObjectGuid::Empty;
    Unit* best = nullptr;
    for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("fight enemies")->Get())
    {
        if (guid == own || guid == skull)
            continue;

        Unit* const unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsInMap(bot) || !unit->IsAlive() || !unit->GetCharmerOrOwnerPlayerOrPlayerItself() ||
            !bot->IsWithinDistInMap(unit, reach))
            continue;

        if (!best || unit->GetMaxHealth() > best->GetMaxHealth())
            best = unit;
    }

    if (best)
    {
        state.CcTarget = best->GetGUID();
        state.CcTargetUntilMs = nowMs + CC_TARGET_KEEP_MS;
    }

    return best;
}

// G4d-c: the enemies (players and their pets) of "fight enemies" within yards of the bot, at most 255
uint8 CcEnemiesNear(PlayerbotAI* botAI, Player* bot, float yards)
{
    uint8 count = 0;
    for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("fight enemies")->Get())
    {
        Unit* const unit = botAI->GetUnit(guid);
        if (unit && unit->IsInMap(bot) && unit->IsAlive() && unit->GetCharmerOrOwnerPlayerOrPlayerItself() &&
            bot->IsWithinDistInMap(unit, yards) && count < UINT8_MAX)
            ++count;
    }

    return count;
}

// A low-effort bot stops controlling when its arena team is behind (the arena frames' health; elsewhere never)
bool CcTeamBehind(Player* bot, CcParams const& params)
{
    if (!params.StopsWhenBehind)
        return false;

    Battleground* const bg = bot->GetBattleground();
    if (!bg || !bg->isArena())
        return false;

    uint32 ownSum = 0;
    uint32 ownCount = 0;
    uint32 enemySum = 0;
    uint32 enemyCount = 0;
    for (auto const& [guid, player] : bg->GetPlayers())
    {
        if (!player || !player->IsInMap(bot))
            continue;

        uint32 const pct = player->IsAlive() ? static_cast<uint32>(player->GetHealthPct()) : 0;
        bool const own = player->GetBgTeamId() == bot->GetBgTeamId();
        (own ? ownSum : enemySum) += pct;
        ++(own ? ownCount : enemyCount);
    }

    if (!ownCount || !enemyCount)
        return false;

    return CcStopsBehind(params, static_cast<uint8>(ownSum / ownCount), static_cast<uint8>(enemySum / enemyCount));
}

// A cone's arc for the AoE guard: wider than the spells' (the guard errs on the side of not casting)
constexpr float CcGuardConeArc = static_cast<float>(M_PI);
constexpr uint32 CC_AREA_RETRY_MS = 10000;  // a cast action whose spell the bot does not know: asked again after this

// The spell id of a cast action (0: no cast action, or a spell the bot does not know yet)
uint32 CcActionSpellId(PlayerbotAI* botAI, Action* action, bool& castAction)
{
    CastSpellAction* const cast = dynamic_cast<CastSpellAction*>(action);
    castAction = cast != nullptr;
    return cast ? botAI->GetAiObjectContext()->GetValue<uint32>("spell id", cast->getSpell())->Get() : 0;
}

// G4c-b AoE guard (Avoid.AoeGuardEnable): mutes a spell action whose damage area (CcResolveSpellArea: around the bot,
// at the action's target, a cone or a chain; its radius + Avoid.AoeGuardMarginYards) covers an enemy the bot keeps out
// (the OwnCc list: the skill model and the own-break window apply). The area is resolved once per action, and only
// while the list holds an enemy (G4c-d); an action without one ends at that lookup. In "pvp cc", so the engine asks it
// before "skill" (no reaction for a muted action); added with its switch only (G4c-d).
class OwnCcAoeGuardMultiplier : public Multiplier
{
public:
    OwnCcAoeGuardMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, "own cc aoe guard") {}

    float GetValue(Action* action) override
    {
        CcConfig const& config = sPlayerbotAIConfig.TacticCc;
        if (!config.AvoidAoeGuardEnable || action == nullptr)
            return 1.0f;

        std::vector<ObjectGuid> const& held = CcOwnExclusions(botAI);
        if (held.empty())
            return 1.0f;

        CcSpellArea const* const area = AreaOf(action);
        if (!area || area->Centre == CcAreaCentre::None)
            return 1.0f;

        Player* const bot = botAI->GetBot();
        Unit* const target = action->GetTarget();
        Unit const* const centre = target && target->IsInMap(bot) ? target : bot;
        float const marginYards = static_cast<float>(config.AvoidAoeGuardMarginYards);
        for (ObjectGuid const& guid : held)
        {
            Unit* const unit = botAI->GetUnit(guid);
            if (!unit || !unit->IsInMap(bot))
                continue;

            if (CcAreaCovers(*area, marginYards, bot->GetDistance(unit), centre->GetDistance(unit),
                             bot->HasInArc(CcGuardConeArc, unit)))
                return 0.0f;
        }

        return 1.0f;
    }

private:
    // The action's spell (a cast action) and its area in the spell store; nullptr while the bot does not know the
    // spell (asked again CC_AREA_RETRY_MS later, a rank learned later; G4c-b review NOTE 2: no lookup per evaluation)
    CcSpellArea const* AreaOf(Action* action)
    {
        auto const it = areas.find(action);
        if (it != areas.end())
            return &it->second;

        uint32 const nowMs = getMSTime();
        auto const unknown = unknownSinceMs.find(action);
        if (unknown != unknownSinceMs.end() && getMSTimeDiff(unknown->second, nowMs) < CC_AREA_RETRY_MS)
            return nullptr;

        bool castAction = false;
        uint32 const spellId = CcActionSpellId(botAI, action, castAction);
        if (!castAction)
            return &areas.emplace(action, CcSpellArea{}).first->second;

        if (!spellId)
        {
            unknownSinceMs[action] = nowMs;
            return nullptr;
        }

        unknownSinceMs.erase(action);
        return &areas.emplace(action, CcResolveSpellArea(sSpellMgr->GetSpellInfo(spellId))).first->second;
    }

    // Per bot: the actions of a bot's context live as long as the bot, so the pointer is a stable key
    std::unordered_map<Action*, CcSpellArea> areas;
    std::unordered_map<Action*, uint32> unknownSinceMs;  // the lookup that found no spell id
};

// G4c-d F4 busy guard (Cc.ChainEnable): a chaining bot waiting for its chain's moment (cc ready's ChainDueAtMs, for
// CC_CHAIN_GUARD_KEEP_MS after its last look) starts no cast, channel or global cooldown of its own that ends after
// that moment; helpful spells (a heal) go. The team cc action is no cast action. The spell's busy time is read once
// per action. In "pvp cc", so the engine asks it before "skill"; added with its switch only.
class CcChainGuardMultiplier : public Multiplier
{
public:
    CcChainGuardMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, "cc chain guard") {}

    float GetValue(Action* action) override
    {
        CcBotState& state = botAI->GetTactics().GetCcState();
        if (!state.ChainGuardUntilMs || action == nullptr)
            return 1.0f;

        uint32 const nowMs = getMSTime();
        if (!FocusBefore(nowMs, state.ChainGuardUntilMs))
        {
            state.ChainGuardUntilMs = 0;
            return 1.0f;
        }

        uint32 const busyMs = BusyOf(action, nowMs);
        if (!busyMs || !CcChainBlocksCast(nowMs, state.ChainDueAtMs, busyMs))
            return 1.0f;

        ++state.ChainGuardMutes;
        return 0.0f;
    }

private:
    // How long the action's spell keeps the bot from casting: its cast time, channel or global cooldown; 0 for no
    // cast action, a helpful spell, or (asked again CC_AREA_RETRY_MS later) a spell the bot does not know
    uint32 BusyOf(Action* action, uint32 nowMs)
    {
        auto const it = busyMs.find(action);
        if (it != busyMs.end())
            return it->second;

        auto const unknown = unknownSinceMs.find(action);
        if (unknown != unknownSinceMs.end() && getMSTimeDiff(unknown->second, nowMs) < CC_AREA_RETRY_MS)
            return 0;

        bool castAction = false;
        uint32 const spellId = CcActionSpellId(botAI, action, castAction);
        if (castAction && !spellId)
        {
            unknownSinceMs[action] = nowMs;
            return 0;
        }

        unknownSinceMs.erase(action);
        SpellInfo const* const info = castAction ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
        uint32 busy = 0;
        if (info && !info->IsPositive())
        {
            busy = std::max(info->CalcCastTime(), info->StartRecoveryTime);
            if (info->IsChanneled())
                busy = std::max<uint32>(busy, static_cast<uint32>(std::max(info->GetDuration(), 0)));
        }

        return busyMs.emplace(action, busy).first->second;
    }

    // Per bot: the actions of a bot's context live as long as the bot, so the pointer is a stable key
    std::unordered_map<Action*, uint32> busyMs;
    std::unordered_map<Action*, uint32> unknownSinceMs;  // the lookup that found no spell id
};

// G4c-b pet call-off (Avoid.PetCallOffEnable): the bot's pets and guardians stop attacking, and stop a cast at, an
// enemy the bot keeps out (at the list's refresh, on the bot's own update)
void CcCallOffPets(Player* bot, CcBotState& state)
{
    auto const held = [&](ObjectGuid const& guid)
    {
        return !guid.IsEmpty() && std::find(state.Excluded.begin(), state.Excluded.end(), guid) != state.Excluded.end();
    };
    for (Unit* const controlled : bot->m_Controlled)
    {
        if (!controlled || !controlled->IsInMap(bot))
            continue;

        bool calledOff = false;
        Unit* const victim = controlled->GetVictim();
        if (victim && held(victim->GetGUID()))
        {
            controlled->AttackStop();
            calledOff = true;
        }

        Spell const* const spell = controlled->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (spell && held(spell->m_targets.GetUnitTargetGUID()))
        {
            controlled->InterruptSpell(CURRENT_GENERIC_SPELL);
            calledOff = true;
        }

        if (calledOff)
            ++state.PetCallOffs;
    }
}
}  // namespace

bool CcOldActionName(std::string_view name, bool crowdControlAction)
{
    auto const& names = crowdControlAction ? std::span<std::string_view const>(OldCcSpellActions)
                                           : std::span<std::string_view const>(OldCcOtherActions);
    return std::find(names.begin(), names.end(), name) != names.end();
}

bool CcImmuneBesidesCyclone(Unit const* target, SpellInfo const* spellInfo)
{
    auto const& allowList = target->m_spellImmune[IMMUNITY_ALLOW_ID];
    if (!allowList.empty() && !allowList.count(spellInfo->Id))
        return true;

    for (auto const& [id, spellId] : target->m_spellImmune[IMMUNITY_ID])
    {
        if (id == spellInfo->Id && !CcFromCyclone(spellId))
            return true;
    }

    for (auto const& [dispel, spellId] : target->m_spellImmune[IMMUNITY_DISPEL])
    {
        if (spellInfo->Dispel && dispel == spellInfo->Dispel && !CcFromCyclone(spellId))
            return true;
    }

    if (!spellInfo->HasAttribute(SPELL_ATTR0_CU_BYPASS_MECHANIC_IMMUNITY))
    {
        uint64 const mechanics = spellInfo->GetAllEffectsMechanicMask();
        for (auto const& [mechanic, spellId] : target->m_spellImmune[IMMUNITY_MECHANIC])
        {
            if (mechanic < 64 && (mechanics & (1ULL << mechanic)) && !CcFromCyclone(spellId))
                return true;
        }
    }

    for (auto const& [aura, spellId] : target->m_spellImmune[IMMUNITY_STATE])
    {
        if (CcFromCyclone(spellId))
            continue;

        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            if (spellInfo->Effects[i].IsEffect() && spellInfo->Effects[i].ApplyAuraName == aura)
                return true;
        }
    }

    // G4c-d re-review NOTE 5: an immunity to an effect type (Unit::IsImmunedToSpellEffect's effect list)
    for (auto const& [effect, spellId] : target->m_spellImmune[IMMUNITY_EFFECT])
    {
        if (CcFromCyclone(spellId))
            continue;

        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            if (spellInfo->Effects[i].IsEffect() && spellInfo->Effects[i].Effect == effect)
                return true;
        }
    }

    return false;
}

float TacticCcMultiplier::GetValue(Action* action)
{
    // Trial x8: no Blind or Gouge of a class row on a player whom the team's periodic damage would free at once
    if (action && botAI->GetBot()->getClass() == CLASS_ROGUE && Tune::Value(botAI, Tune::Key::Try8, 0.0f) > 0.0f)
        if (std::string const name = action->getName(); name == "blind" || name == "gouge")
            if (Unit* const target = action->GetTarget();
                target && target->IsPlayer() && CcTeamDotOn(target, botAI->GetBot()))
                return 0.0f;
    // Most actions end at the cached lookup
    if (action == nullptr || !IsOldCcAction(action) || !botAI->TacticEnabledHere(TacticId::Cc) ||
        !CcKnownAtSkill(botAI))
        return 1.0f;

    return 0.0f;
}

bool TacticCcMultiplier::IsOldCcAction(Action* action)
{
    auto const it = oldCcActions.find(action);
    if (it != oldCcActions.end())
        return it->second;

    // getName() builds a string; resolved once per action and bot
    std::string const name = action->getName();
    bool const old = CcOldActionName(name, dynamic_cast<CastCrowdControlSpellAction*>(action) != nullptr);
    return oldCcActions.emplace(action, old).first->second;
}

void PvpCcStrategy::InitMultipliers(std::vector<Multiplier*>& multipliers)
{
    multipliers.push_back(new TacticCcMultiplier(botAI));
    // G4c-d: the guards only with their switches (G4c-c review C2: the AoE guard cost as much as tactic cc); a switch
    // turned on later reaches a bot when its engine is built again; G6d-a: a class of Avoid.AoeGuardExemptClasses has
    // no AoE guard
    CcConfig const& config = sPlayerbotAIConfig.TacticCc;
    if (config.AvoidAoeGuardEnable && !CcGuardExempt(config.AvoidAoeGuardExemptClasses, botAI->GetBot()->getClass()))
        multipliers.push_back(new OwnCcAoeGuardMultiplier(botAI));

    if (config.CcChainEnable)
        multipliers.push_back(new CcChainGuardMultiplier(botAI));
}

void TacticCcStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    triggers.push_back(new TriggerNode("cc ready", {NextAction("team cc", TeamCcRelevance)}));
    triggers.push_back(new TriggerNode("own cc target", {NextAction("cc retarget", CcRetargetRelevance)}));
}

void TacticCcStrategy::AppendTargetExclusions(GuidSet& exclusions, TargetValueExclusionType type)
{
    if (type == TargetValueExclusionType::TankTarget)
        return;

    for (ObjectGuid const& guid : CcOwnExclusions(botAI))
        exclusions.insert(guid);
}

std::vector<ObjectGuid> const& CcOwnExclusions(PlayerbotAI* botAI)
{
    CcBotState& state = botAI->GetTactics().GetCcState();
    uint32 const nowMs = getMSTime();
    // 0: no moment stored; to FocusBefore it lies ahead once the server has run for 24.9 days
    if (state.ExcludedUntilMs && FocusBefore(nowMs, state.ExcludedUntilMs))
        return state.Excluded;

    state.ExcludedUntilMs = nowMs + CC_EXCLUDE_REFRESH_MS;
    state.Excluded.clear();
    if (!botAI->TacticEnabledHere(TacticId::OwnCc))
        return state.Excluded;

    Player* const bot = botAI->GetBot();
    // The skill model (CcBreaksOwnNow): below the known skill, or in the own-break window, the bot breaks it
    bool const breaksOwn = CcBreaksOwnNow(botAI, state, nowMs);
    if (breaksOwn)
        return state.Excluded;

    // What the bot fights: its attackers, its target and the skull (what the target picks read); G4c-b: with
    // Avoid.ExcludeFightEnemies every enemy of "fight enemies" (G4b-b review NOTE 7: a battleground's CC'd enemy that
    // is none of these), with Avoid.PetCallOffEnable its pets' victims
    CcConfig const& config = sPlayerbotAIConfig.TacticCc;
    AiObjectContext* const context = botAI->GetAiObjectContext();
    Unit* const current = context->GetValue<Unit*>("current target")->Get();
    Group* const group = bot->GetGroup();
    auto const consider = [&](ObjectGuid const& guid)
    {
        if (guid.IsEmpty() || std::find(state.Excluded.begin(), state.Excluded.end(), guid) != state.Excluded.end())
            return;

        Unit* const unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsInMap(bot) || !unit->IsAlive())
            return;

        // CF.338 (6): the base's control clause decides, read only for a unit the team holds
        bool const held = CcTeamBreakableAura(unit, bot) != nullptr;
        if (CcKeepsOut(held, held && CombatTarget::RefusedForControl(botAI, unit), false, breaksOwn))
            state.Excluded.push_back(guid);
    };

    for (ObjectGuid const& guid : context->GetValue<GuidVector>("attackers")->Get())
        consider(guid);

    consider(current ? current->GetGUID() : ObjectGuid::Empty);
    consider(group ? group->GetTargetIcon(FOCUS_ICON_SKULL) : ObjectGuid::Empty);
    if (config.AvoidExcludeFightEnemies)
    {
        for (ObjectGuid const& guid : context->GetValue<GuidVector>("fight enemies")->Get())
            consider(guid);
    }

    if (config.AvoidPetCallOffEnable)
    {
        for (Unit* const controlled : bot->m_Controlled)
        {
            Unit* const victim = controlled ? controlled->GetVictim() : nullptr;
            consider(victim ? victim->GetGUID() : ObjectGuid::Empty);
        }

        CcCallOffPets(bot, state);
    }

    return state.Excluded;
}

bool CcTargetKeptOut(PlayerbotAI* botAI, Unit const* target)
{
    if (!target)
        return false;

    std::vector<ObjectGuid> const& excluded = CcOwnExclusions(botAI);
    return std::find(excluded.begin(), excluded.end(), target->GetGUID()) != excluded.end();
}

bool OwnCcTargetTrigger::IsActive()
{
    return botAI->TacticEnabledHere(TacticId::OwnCc) && CcTargetKeptOut(botAI, AI_VALUE(Unit*, "current target"));
}

bool CcRetargetAction::isUseful() { return CcTargetKeptOut(botAI, AI_VALUE(Unit*, "current target")); }

bool CcRetargetAction::Execute(Event /*event*/)
{
    Unit* const current = AI_VALUE(Unit*, "current target");
    if (!current)
        return false;

    ObjectGuid const guid = current->GetGUID();
    for (CurrentSpellTypes const type : {CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL, CURRENT_AUTOREPEAT_SPELL})
    {
        Spell* const spell = bot->GetCurrentSpell(type);
        if (spell && spell->m_targets.GetUnitTargetGUID() == guid)
            bot->InterruptSpell(type);
    }

    if (bot->GetVictim() == current)
        bot->AttackStop();

    Pet* const pet = bot->GetPet();
    if (pet && pet->GetVictim() == current)
        pet->AttackStop();

    context->GetValue<Unit*>("current target")->Set(nullptr);
    bot->SetSelection(ObjectGuid::Empty);
    // The target picks run again at once, without the held enemy
    context->GetValue<Unit*>("dps target")->Reset();
    context->GetValue<Unit*>("enemy player target")->Reset();
    return true;
}

bool CcReadyTrigger::IsActive()
{
    if (!botAI->TacticEnabledHere(TacticId::Cc))
        return false;

    CcBotState& state = botAI->GetTactics().GetCcState();
    uint32 const nowMs = getMSTime();
    if (state.PickUntilMs && FocusBefore(nowMs, state.PickUntilMs))
        return state.PickRow != CC_NO_ROW;

    state.PickUntilMs = nowMs + CC_READY_REFRESH_MS;
    state.PickRow = CC_NO_ROW;
    state.PickIsChain = false;
    Player* const bot = botAI->GetBot();
    bool const guarding = state.ChainGuardUntilMs && FocusBefore(nowMs, state.ChainGuardUntilMs);
    if (!bot->IsAlive() || bot->IsNonMeleeSpellCast(false, false, true) ||
        !botAI->GetTactics().TacticActive(TacticId::Cc))
    {
        // G4c-d F4: a cast of the bot's own still running at the chain's moment delays the chain (counted at its
        // landing, tactics.chainBusy); the guard stays while it runs
        if (guarding && bot->IsAlive() && bot->IsNonMeleeSpellCast(false, false, true))
        {
            state.ChainGuardUntilMs = nowMs + CC_CHAIN_GUARD_KEEP_MS;
            if (!FocusBefore(nowMs, state.ChainDueAtMs))
                state.ChainBusySeen = true;
        }

        state.ReadySinceMs = 0;
        return false;
    }

    CcRefreshTable(bot, state, nowMs);
    CcRowMask comboMask = 0;
    CcRowMask ready = CcReadyRows(bot, state, nowMs, comboMask);
    // On the move only what goes at once; a wait that has begun goes on
    if (ready && bot->isMoving())
    {
        ready = CcInstantRows(bot, state, ready);
        if (!ready)
            return false;
    }
    // Under an enemy's interrupt too: a stopped cast locks the school out
    if (ready && Tune::Value(botAI, Tune::Key::Try1, 1.0f) > 0.0f && CcCastStopped(botAI, bot))
        ready = CcInstantRows(bot, state, ready);
    if (float const longS = Tune::Value(botAI, Tune::Key::Try13, 0.0f); ready && longS > 0.0f)
        ready = CcKeepLong(botAI, bot, state, ready, longS);
    // Trial: x7 below 0 no control at all
    if (Tune::Value(botAI, Tune::Key::Try7, 0.0f) < 0.0f)
        ready = 0;
    state.ReadyMask = ready;
    CcConfig const& config = sPlayerbotAIConfig.TacticCc;
    bool const chosen = Tune::Value(botAI, Tune::Key::CcChoice, true);
    CcParams params = state.Params;
    if (chosen)
        params.MinExpectedMs = std::min(params.MinExpectedMs, Tune::Value(botAI, Tune::Key::Try9, CC_WORTH_MS));
    bool const chains =
        params.Chains && (config.CcChainEnable != 0 || Tune::Value(botAI, Tune::Key::Try4, 0.0f) > 0.0f);
    CcTargetPick pick;
    if ((ready || chosen) && !CcMoonTarget(botAI, bot, pick))
    {
        if (chosen)
            pick = CcChooseTarget(botAI, bot, state, params, comboMask, nowMs);
        else
            pick.unit = CcStrongestTarget(botAI, bot, state, nowMs, CcLongestReach(state, ready));
    }
    Unit* const ccTarget = pick.unit;
    bool const onMoon = pick.onMoon;
    if (!ccTarget)
    {
        state.ReadySinceMs = 0;
        return false;
    }

    // A wrong-target window: the CC goes on the bot's own target instead (whoever is near; low skill)
    Unit* const current = AI_VALUE(Unit*, "current target");
    Unit* target = ccTarget;
    if (CcWrongTarget(params, bot->GetGUID().GetCounter(), nowMs) && current && current != ccTarget &&
        current->IsAlive() && bot->IsValidAttackTarget(current))
    {
        target = current;
        pick.use = ControlChoice::Use::Any;
    }

    // No CC on a target immune to all (cyclone, banish, a bubble); a root on it is seen in PickCc (no root on top,
    // the loss-of-control rows still go). G4c-d F1: a chaining bot goes on through its team's own cyclone (nothing
    // else keeps the target immune) and lands just after its end.
    ready = CcRowsFor(CcComboRowsOn(bot, state, ready, comboMask, target), pick.use);
    bool const immuneAll = CcImmuneAll(target);
    bool const throughCyclone = immuneAll && chains && CcImmuneOnlyByCyclone(target);
    if (chosen && !onMoon)
        ready = CcPetRows(botAI, CcRowsThatTake(ready, bot, state, target), target);
    if (!ready || (immuneAll && !throughCyclone) || CcTeamBehind(bot, params))
    {
        state.ReadySinceMs = 0;
        return false;
    }

    // A controlled target: only a chaining bot (G4c, Cc.ChainEnable) goes on, and only on its team's CC (the visible
    // aura that ends last: its remaining time and DR group); anyone else's control, or no chains, waits as in G4b. A
    // teammate's CC on his cast bar at the target counts as pending.
    CcChainView view;
    uint8 activeGroup = 0;
    if (CcUnitControlled(target) || throughCyclone)
    {
        uint32 elapsedMs = 0;
        view.AuraOnTarget = chains && CcTeamControlAura(target, bot, view.RemainingMs, elapsedMs, activeGroup);
        if (!view.AuraOnTarget)
        {
            state.ReadySinceMs = 0;
            return false;
        }

        // G4c-d F3: the bot starts its expected delay sooner; F1: after the cyclone's end by a margin with noise
        // (per bot and end)
        view.ReactMs = CcChainReactMs(botAI, state);
        view.ImmuneUntilEnd = throughCyclone;
        if (throughCyclone)
            view.AfterMs = CC_CHAIN_AFTER_MIN_MS +
                           static_cast<uint32>(SplitMix64(bot->GetGUID().GetRawValue() ^ CcSalt::ChainAfter ^
                                                          ((nowMs + view.RemainingMs) / CC_READY_REFRESH_MS)) %
                                               (CC_CHAIN_AFTER_SPREAD_MS + 1));

        // G4c-b: the opponent memory moves the chain's moment before the dispel this enemy's CC got so far (not a
        // cyclone's: it ends the immunity only at its end)
        if (config.CcOpponentMemoryEnable && !throughCyclone)
            view.RemainingMs =
                CcChainRemainingMs(view.RemainingMs, elapsedMs,
                                   state.Opponents.DispelMeanMs(bot->GetInstanceId(), target->GetGUID().GetRawValue(),
                                                                config.CcOpponentMinEvents),
                                   config.CcDispelMarginMs);
    }

    if (chains)
        view.PartnerCastPending = CcTeamCastingCcAt(bot, target->GetGUID());

    // A patient bot holds a ready CC for the kill window: its own target low; a chain under way is not held, nor what
    // helps to kill the own target itself
    if (!state.ReadySinceMs)
        state.ReadySinceMs = nowMs;

    bool const killWindow =
        current && current != target && current->IsAlive() && current->GetHealthPct() <= CC_KILL_WINDOW_PCT;
    bool const holdable = !view.AuraOnTarget && pick.use != ControlChoice::Use::Stay;
    if ((holdable && CcHolds(params, nowMs - state.ReadySinceMs, killWindow)) || CcHealerNeeded(bot))
        return false;

    CcPickInput input = CcInputFor(bot, state, params, target, ready, nowMs);
    // A chain adds control only (G4c-a review NOTE 1: a root's damage would break the team's CC and control nothing)
    input.ControlOnly = (onMoon && target == ccTarget) || view.AuraOnTarget;
    input.ActiveGroup = activeGroup;
    // G4c-b DotGuard: no CC that damage breaks on a target the team's periodic damage hits (a bot that keeps its
    // team's CC); G6d-a: not for a class of Avoid.DotGuardExemptClasses
    input.TeamDotOn =
        pick.use == ControlChoice::Use::Solid ||
        (config.AvoidDotGuardEnable && !CcGuardExempt(config.AvoidDotGuardExemptClasses, bot->getClass()) &&
         botAI->TacticEnabledHere(TacticId::OwnCc) && !CcBreaksOwnNow(botAI, state, nowMs) && CcTeamDotOn(target, bot));

    // G4d-c: a ready self-centred row (howl of terror) goes before its group's other rows when it is instant now or
    // reaches a second enemy (PickCc); asked only while one is ready
    if (CcRowMask const selfAoe = ready & CC_SELF_AOE_ROWS)
    {
        input.AoeEnemies = CcEnemiesNear(botAI, bot, CC_SELF_AOE_COUNT_YARDS);
        for (uint8 index = 0; index < CC_OPTION_COUNT; ++index)
        {
            CcRowMask const bit = CcOptionBit(index);
            if ((selfAoe & bit) && (!state.Spells[index].CastMs || !CcCastMsNow(bot, state, static_cast<int8>(index))))
                input.InstantMask |= bit;
        }
    }

    // A chaining bot whose memory leaves no group that lands (immune, too short) has no row and waits
    int8 const row = PickCc(input, state.Spells, params);
    if (row == CC_NO_ROW)
        return false;

    // G4c-d re-review NOTE 4: through the team's cyclone only when nothing else keeps the target immune to the row
    // (a cycloned warrior in berserker rage: no pick, so the busy guard does not hold the bot's casts for nothing)
    if (throughCyclone)
    {
        SpellInfo const* const info = sSpellMgr->GetSpellInfo(state.KnownSpell[row]);
        if (!info || CcImmuneBesidesCyclone(target, info))
            return false;
    }

    // The chain's moment: the CC lands leadMs before the team's CC ends; the answer is asked again at that
    // moment rather than a whole refresh later (the engine's cadence and the reaction model add the spread, DT.11)
    uint32 const castMs = CcCastMsNow(bot, state, row);
    uint32 const leadMs = Tune::Value(botAI, Tune::Key::CcLead, params.ChainLeadMs);
    if (chains && !ChainDue(view, castMs, leadMs, true))
    {
        ++state.ChainWaits;
        uint32 const waitMs = CcChainWaitMs(view, castMs, leadMs);
        if (waitMs && waitMs < CC_READY_REFRESH_MS)
            state.PickUntilMs = nowMs + waitMs;

        // G4c-d F4: until the moment the busy guard holds the bot's casts that would end after it
        if (waitMs)
        {
            if (!guarding)
                state.ChainBusySeen = false;

            state.ChainDueAtMs = nowMs + waitMs;
            state.ChainGuardUntilMs = nowMs + CC_CHAIN_GUARD_KEEP_MS;
        }

        return false;
    }

    if (!Steering::SeesToAct(bot, target))
        return false;

    // G4c-d: a chain due now: the guard holds the bot's other casts until it goes, the moment is kept for the delay
    // the bot learns, and on the team's cyclone the cast waits until it lands after the end (TeamCcAction::isPossible)
    state.ChainImmuneEndMs = 0;
    if (view.AuraOnTarget)
    {
        if (!guarding)
            state.ChainBusySeen = false;

        state.ChainDueAtMs = nowMs;
        state.ChainGuardUntilMs = nowMs + CC_CHAIN_GUARD_KEEP_MS;
        if (!state.ChainDueSinceMs || getMSTimeDiff(state.ChainDueSinceMs, nowMs) > CC_CHAIN_REACT_CAP_MS)
        {
            state.ChainDueSinceMs = nowMs;
            state.ChainHeldImmune = false;
        }

        if (view.ImmuneUntilEnd)
            state.ChainImmuneEndMs = nowMs + view.RemainingMs + view.AfterMs;
    }

    state.PickRow = row;
    state.PickIsChain = view.AuraOnTarget;
    state.PickTarget = target->GetGUID();
    state.PickCcTarget = ccTarget->GetGUID();
    return true;
}

// The trigger's tests in its order, without reach and sight; a change there belongs here too
CcWished CcWish(PlayerbotAI* botAI, float farther, bool underway)
{
    BotTactics& tactics = botAI->GetTactics();
    CcBotState const& kept = tactics.GetCcState();
    Player* const bot = botAI->GetBot();
    if (!kept.TableBuilt || !kept.KnownMask || !bot->IsAlive() || !tactics.TacticActive(TacticId::Cc))
        return {};

    // The shared helpers note what they find in the state: here in a copy
    CcBotState state = kept;
    uint32 const nowMs = getMSTime();
    if (underway)
        state.FailedMask = 0;

    CcRowMask comboMask = 0;
    CcRowMask ready = CcReadyRows(bot, state, nowMs, comboMask);
    if (ready && Tune::Value(botAI, Tune::Key::Try1, 1.0f) > 0.0f && CcCastStopped(botAI, bot))
        ready = CcInstantRows(bot, state, ready);
    // Nobody walks up to an enemy for a control round himself
    ready &= ~(comboMask | CC_SELF_AOE_ROWS);
    for (uint8 index = 0; index < CC_OPTION_COUNT; ++index)
    {
        CcRowMask const bit = CcOptionBit(index);
        if (!(ready & bit))
            continue;

        SpellInfo const* const info = sSpellMgr->GetSpellInfo(state.KnownSpell[index]);
        bool const needsForm = info->Stances && !info->HasAttribute(SPELL_ATTR2_ALLOW_WHILE_NOT_SHAPESHIFTED);
        if (CC_OPTIONS[index].NeedsStealth || needsForm || botAI->LeftOutSpell(info->Id))
            ready &= ~bit;
    }

    if (!ready)
        return {};

    CcTargetPick pick;
    float const reach = CcLongestReach(state, ready);
    if (!CcMoonTarget(botAI, bot, pick))
    {
        pick.unit = CcStrongestTarget(botAI, bot, state, nowMs, reach);
        if (!pick.unit)
            pick.unit = CcStrongestTarget(botAI, bot, state, nowMs, reach + farther);
    }
    Unit* const target = pick.unit;
    CcParams const& params = state.Params;
    if (!target || CcWrongTarget(params, bot->GetGUID().GetCounter(), nowMs) || CcImmuneAll(target) ||
        CcUnitControlled(target) || CcTeamBehind(bot, params) || CcHealerNeeded(bot))
        return {};

    CcConfig const& config = sPlayerbotAIConfig.TacticCc;
    if (params.Chains && config.CcChainEnable && CcTeamCastingCcAt(bot, target->GetGUID()))
        return {};

    Unit* const current = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    bool const killWindow =
        current && current != target && current->IsAlive() && current->GetHealthPct() <= CC_KILL_WINDOW_PCT;
    if (!underway && CcHolds(params, state.ReadySinceMs ? nowMs - state.ReadySinceMs : 0, killWindow))
        return {};

    CcPickInput input;
    input.ReadyMask = ready;
    input.TargetIsPlayer = target->IsPlayer();
    input.DrAsPlayer = target->GetCharmerOrOwnerPlayerOrPlayerItself() != nullptr;
    input.CreatureType = static_cast<uint8>(target->GetCreatureType());
    input.DistanceYards = bot->GetDistance(target);
    input.TargetInCombat = target->IsInCombat();
    input.Rooted = target->HasUnitState(UNIT_STATE_ROOT);
    input.ControlOnly = pick.onMoon;
    input.TeamDotOn =
        config.AvoidDotGuardEnable && !CcGuardExempt(config.AvoidDotGuardExemptClasses, bot->getClass()) &&
        botAI->TacticEnabledHere(TacticId::OwnCc) && !CcBreaksOwnNow(botAI, state, nowMs) && CcTeamDotOn(target, bot);
    if (params.DrAware)
        input.Levels = state.Memory.Levels(target->GetGUID().GetRawValue(), nowMs);

    // A row that reaches the target already is the one the trigger would pick
    int8 row = PickCc(input, state.Spells, params);
    float const between = bot->GetExactDist(target) - input.DistanceYards;
    if (row == CC_NO_ROW)
    {
        input.DistanceYards = 0.0f;
        row = PickCc(input, state.Spells, params);
    }

    if (row == CC_NO_ROW)
        return {};

    return {target->GetGUID(), state.KnownSpell[row], CcLongestReach(state, CcOptionBit(row)) + between};
}

Unit* TeamCcAction::GetTarget()
{
    CcBotState& state = botAI->GetTactics().GetCcState();
    return state.PickTarget.IsEmpty() ? nullptr : botAI->GetUnit(state.PickTarget);
}

bool TeamCcAction::isUseful() { return botAI->GetTactics().GetCcState().PickRow != CC_NO_ROW; }

bool TeamCcAction::isPossible()
{
    CcBotState& state = botAI->GetTactics().GetCcState();
    if (state.PickRow == CC_NO_ROW)
        return false;

    // G4c-d F1: a chain onto the team's cyclone goes only when it lands after its end (the hasted cast time)
    if (state.ChainImmuneEndMs &&
        CcLandsInImmunity(getMSTime(), CcCastMsNow(botAI->GetBot(), state, state.PickRow), state.ChainImmuneEndMs))
    {
        state.ChainHeldImmune = true;
        return false;
    }

    Unit* const target = GetTarget();
    uint32 const spellId = state.KnownSpell[state.PickRow];
    if (!target || !spellId)
        return false;
    if (botAI->CanCastSpell(spellId, target, true))
        return true;

    // What the bot cannot cast now must not stand in the way of its other controls
    Player* const bot = botAI->GetBot();
    if (!bot->IsNonMeleeSpellCast(false, false, true) &&
        !bot->GetSpellHistory()->HasGlobalCooldown(sSpellMgr->GetSpellInfo(spellId)))
    {
        CcWaitRow(state, state.PickRow, CC_REFUSED_WAIT_MS);
        state.PickRow = CC_NO_ROW;
        state.PickUntilMs = 0;
    }
    return false;
}

bool TeamCcAction::Execute(Event /*event*/)
{
    CcBotState& state = botAI->GetTactics().GetCcState();
    int8 const row = state.PickRow;
    bool const pickedChain = state.PickIsChain;
    Unit* const target = GetTarget();
    state.PickRow = CC_NO_ROW;
    state.PickIsChain = false;
    state.PickUntilMs = 0;
    if (row == CC_NO_ROW || !target)
        return false;

    // The trap row casts the trap spell (it goes down at the hunter's feet; the row's reach is 5 yd). G4d-c: the CC
    // immune line (PlayerbotAI::CastSpell) names a cast of this action as the tactic's
    state.TeamCcCasting = true;
    bool const cast = botAI->CastSpell(state.KnownSpell[row], target);
    state.TeamCcCasting = false;
    if (!cast)
    {
        // Refused before the core saw it: the bot still walks or turns to the target (PlayerbotAI::CastSpell). The next
        // try goes out
        if (botAI->LastPrepareResult() < 0)
            return false;

        CcWaitRow(state, row, CC_FAILED_BACKOFF_MS);
        return false;
    }

    // G4c-d F2/F3: the cast's aura (only its landing counts as the chain the bot picked: noted at the pick) and the
    // delay from the chain's moment, learned unless a cast of the bot's own or the cyclone held it
    uint32 const nowMs = getMSTime();
    bool const chain = pickedChain;
    // G4d: one line per cast (the run counts the casts per spell; the records' cc.cast counts per DR group)
    if (sLog->ShouldLog("playerbots", LogLevel::LOG_LEVEL_TRACE))
    {
        SpellInfo const* const info = sSpellMgr->GetSpellInfo(state.KnownSpell[row]);
        uint8 const group = state.Spells[row].Group;
        LOG_TRACE("playerbots", "CC cast: {} {} ({}, row {} {}) on {} group {} ({}){}, ok at {} ms", bot->GetName(),
                  info && info->SpellName[0] ? info->SpellName[0] : "?", state.KnownSpell[row], CC_OPTIONS[row].Action,
                  CC_OPTIONS[row].SpellId, target->GetName(),
                  group < PVPTEST_DR_GROUP_COUNT ? PVPTEST_DR_GROUP_NAMES[group] : "?", group, chain ? " chain" : "",
                  nowMs);
    }

    if (chain && state.ChainDueSinceMs && getMSTimeDiff(state.ChainDueSinceMs, nowMs) <= CC_CHAIN_REACT_CAP_MS &&
        !state.ChainBusySeen && !state.ChainHeldImmune)
    {
        state.ChainReactMs = CcLearnChainReactMs(state.ChainReactMs, getMSTimeDiff(state.ChainDueSinceMs, nowMs),
                                                 state.ChainReactLearned);
        state.ChainReactLearned = true;
    }

    state.CastAuraSpell = state.Spells[row].AuraSpellId ? state.Spells[row].AuraSpellId : state.KnownSpell[row];
    state.CastAtMs = nowMs;
    state.CastWasChain = chain;
    state.CastWasBusy = chain && state.ChainBusySeen;
    state.ChainDueSinceMs = 0;
    state.ChainGuardUntilMs = 0;
    state.ChainImmuneEndMs = 0;
    state.ChainBusySeen = false;
    state.ChainHeldImmune = false;
    state.ReadySinceMs = 0;
    ++state.Casts;
    botAI->GetTactics().NoteTacticUse(TacticId::Cc);
    return true;
}

void TacticInterruptStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    Player* const bot = botAI->GetBot();
    auto const knows = [this](char const* spell)
    { return botAI->GetAiObjectContext()->GetValue<uint32>("spell id", spell)->Get() != 0; };
    auto const add = [&triggers](char const* trigger, char const* action, float relevance)
    { triggers.push_back(new TriggerNode(trigger, {NextAction(action, relevance)})); };

    // The spec index (talent tab) of the spec tables that wire their own kick (ShadowTable.h: the silence rows;
    // MarksmanshipTable.h: silencing shot), which is never doubled here
    uint8 const tab = AiFactory::GetPlayerSpecTab(bot);
    switch (bot->getClass())
    {
        case CLASS_MAGE:
            // the mage tables hold counterspell on the bot's own target and on an enemy healer (KC.46)
            if (knows("counterspell"))
                add("tactic interrupt counterspell", "counterspell", ACTION_INTERRUPT + 1);
            break;
        case CLASS_PRIEST:
            if (tab != PRIEST_TAB_SHADOW && knows("silence"))
            {
                add("tactic interrupt silence", "silence", ACTION_INTERRUPT + 1);
                add("tactic interrupt silence on enemy healer", "silence on enemy healer", ACTION_INTERRUPT);
            }
            break;
        case CLASS_HUNTER:
            if (tab != HUNTER_TAB_MARKSMANSHIP && knows("silencing shot"))
                add("tactic interrupt silencing shot", "silencing shot", ACTION_INTERRUPT);
            break;
        default:
            break;
    }
}
