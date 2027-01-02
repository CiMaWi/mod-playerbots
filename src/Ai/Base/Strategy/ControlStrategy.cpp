/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ControlStrategy.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "ArenaCc.h"
#include "ArenaCcSpells.h"
#include "BotTactics.h"
#include "BotTacticsInternal.h"
#include "CastPayNow.h"
#include "CcState.h"
#include "CombatTarget.h"
#include "ControlAuras.h"
#include "ControlChoice.h"
#include "DruidShapeshiftActions.h"
#include "EnemyPicture.h"
#include "FocusBasics.h"
#include "GenericSpellActions.h"
#include "Group.h"
#include "GroupClaimsBot.h"
#include "Map.h"
#include "NaturalTurn.h"
#include "Pet.h"
#include "PetRules.h"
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
#include "TeamRead.h"
#include "Timer.h"
#include "Tune.h"

namespace
{
constexpr int8 CC_ARROW_ROW = CcOptionIndex("freezing arrow");
static_assert(CC_ARROW_ROW != CC_NO_ROW, "freezing arrow is in CC_OPTIONS");
constexpr CcRowMask CC_CYCLONE_ROW = CcOptionBit(static_cast<uint8>(CcOptionIndex("cyclone on cc")));
// From the cast until the arrow's trap has sprung: up to 0.9 s of flight, 1 s to arm, one update of the object
constexpr uint32 CC_ARROW_SPRINGS_MS = 2500;

// Below the team plan's mark follow (ACTION_HIGH + 30) and the plan (+ 31), above the rotations: the old "cyclone on
// cc" relevance (42), the highest of the old cc strategies, so a class keeps its CC's rank against heals and
// interrupts. A healer's critical heal (ACTION_CRITICAL_HEAL, 30) still goes first: the trigger holds a healer's CC
// while a teammate is below CriticalHealth (CcHealerNeeded; G4b-a review NOTE 4). A relevance below 30 for healers
// would put the CC under every heal of the rotation, so a healer would never control.
constexpr float TeamCcRelevance = ACTION_HIGH + 22.0f;

// The way to a set-up's hold: what "team cc" can press from here goes first
constexpr float TeamHoldWayRelevance = TeamCcRelevance - 1.0f;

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
    return (botAI->GetBotSkill().GetTacticGate().KnownMask & TacticBit(TacticId::Cc)) != 0 ||
           botAI->GetBotSkill().Full();
}

// OwnCc's skill model (G4b-b): below the tactic's known skill the bot does not look for its team's CC (it breaks it);
// above it the own-break window of low skill lets it break it now and then (CcParams::OwnBreakPct, 0 from
// OwnBreakNeverFromSkill)
bool CcBreaksOwnNow(PlayerbotAI* botAI, CcBotState const& state, uint32 nowMs)
{
    bool const known = (botAI->GetBotSkill().GetTacticGate().KnownMask & TacticBit(TacticId::OwnCc)) != 0 ||
                       botAI->GetBotSkill().Full();
    return !known || CcBreaksOwn(state.Params, botAI->GetBot()->GetGUID().GetCounter(), nowMs);
}

bool CcImmuneAll(Unit const* unit)
{
    return unit->IsImmunedToDamage(SPELL_SCHOOL_MASK_NORMAL) && unit->IsImmunedToDamage(SPELL_SCHOOL_MASK_MAGIC);
}

// G4c-d review: the bot's real cast time of a row (haste: Icy Veins, gear), not the table's DBC base time
uint32 CcCastMsNow(Player* bot, CcBotState const& state, int8 row)
{
    SpellInfo const* const info = sSpellMgr->GetSpellInfo(state.KnownSpell[row]);
    return info ? info->CalcCastTime(bot) : state.Spells[row].CastMs;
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

// The rows of `part` that `of`'s form forbids and it leaves the form for (SetupRules::LeavesForm, by its side's key)
CcRowMask CcFormLeft(PlayerbotAI* ofAI, Player const* of, CcRowMask part)
{
    // The cheapest test first: nothing but the Cyclone, and no other bot than a druid in the tree
    bool const cyclone = part & CC_CYCLONE_ROW;
    bool const tree = of->GetShapeshiftForm() == FORM_TREE;
    if (!cyclone || !tree)
        return 0;
    bool const key = Tune::Value(ofAI, Tune::Key::SetupTree, of->InArena());
    return SetupRules::LeavesForm(tree, cyclone, true, key) ? CC_CYCLONE_ROW : 0;
}

// The rows the bot can start now: known, off cooldown, not waiting after a failed cast, a finisher with combo points
// on some target (comboMask; CcComboRowsOn keeps it only with points on the CC target), a spell it can pay now and the
// core takes in the bot's form (CcFormTakes: bash in bear form, maim in cat form; a refused cast would back the row
// off). A druid does not leave the tree of life for a control: measured, it heals less by more than the control is
// worth. The one exception is the hold of a set-up (CcFormLeft): formLeft
CcRowMask CcReadyRows(Player* bot, CcBotState& state, uint32 nowMs, CcRowMask formLeft, CcRowMask& comboMask)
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
        if (!info || (!(formLeft & bit) && !CcFormTakes(bot, info)) || !CanPayNow(bot, info))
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

// A healer holds its CC while a teammate (or itself) is below CriticalHealth: the critical heal first. In an arena any
// teammate, for it is one fight; elsewhere (a battleground's raid is all over the map) one within heal range
bool CcHealerNeeded(PlayerbotAI* botAI, Player* bot)
{
    if (!PlayerbotAI::IsHeal(bot))
        return false;

    float const critical = static_cast<float>(sPlayerbotAIConfig.CriticalHealth);
    Group* const group = bot->GetGroup();
    if (!group)
        return bot->GetHealthPct() < critical;

    bool const arena = botAI->GetTacticContext() == TacticContext::Arena;
    float const reach = botAI->GetRange("heal");
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* const member = ref->GetSource();
        if (ReachRule::InReach(bot, member) && member->IsInMap(bot) && member->IsAlive() &&
            member->GetHealthPct() < critical && (arena || bot->IsWithinDistInMap(member, reach)))
            return true;
    }

    return false;
}

float CcReachOf(CcBotState const& state, int8 row)
{
    CcOption const& option = CC_OPTIONS[row];
    return option.ReachYards ? static_cast<float>(option.ReachYards) : state.Spells[row].RangeYards;
}

// ... from edge to edge at the healer a set-up holds: the bot walks so far and presses there, so it is the true one
float CcHoldReach(Player const* of, CcBotState const& state, int8 row, Unit const* healer)
{
    bool const round = CC_SELF_AOE_ROWS & CcOptionBit(static_cast<uint8>(row));
    return SetupRules::ReachFrom(CcReachOf(state, row), round, of->GetExactDist(healer) - of->GetDistance(healer));
}

// The rows of CC_OPTIONS a unit may get for its use: the own target only a stun or a horror, or the set-up's silence
CcRowMask CcRowsFor(CcRowMask rows, ControlChoice::Use use)
{
    if (use != ControlChoice::Use::Stay)
        return rows;

    for (uint8 index = 0; index < CC_OPTION_COUNT; ++index)
        if (CC_OPTIONS[index].Kind != CcKind::Stun && CC_OPTIONS[index].Kind != CcKind::Horror &&
            CC_OPTIONS[index].Kind != CcKind::Silence)
            rows &= ~CcOptionBit(index);
    return rows;
}

// An arrow sets its trap where the unit was: a moving one is gone before it springs. Asked for the plan's own target
// too
CcRowMask CcRowsAtPlace(CcRowMask rows, Unit const* unit)
{
    return unit->isMoving() ? rows & ~CcOptionBit(CC_ARROW_ROW) : rows;
}

// Without the rows the unit is immune to now (a stun into Bladestorm), those that do not work on what it is now (a
// form's creature type) and those that need its face while it looks away (Gouge): such a cast is refused, and the
// target would stand in the way of another one
CcRowMask CcRowsThatTake(CcRowMask rows, Player* bot, CcBotState const& state, Unit* unit)
{
    rows = CcRowsAtPlace(rows, unit);
    for (uint8 index = 0; index < CC_OPTION_COUNT; ++index)
    {
        if (!(rows & CcOptionBit(index)))
            continue;

        SpellInfo const* const info = sSpellMgr->GetSpellInfo(state.KnownSpell[index]);
        SpellInfo const* const aura = sSpellMgr->GetSpellInfo(state.Spells[index].AuraSpellId);
        if (!info || !info->CheckTargetCreatureType(unit) || unit->IsImmunedToSpell(info) ||
            (aura && unit->IsImmunedToSpell(aura)) ||
            (info->HasAttribute(SPELL_ATTR0_CU_REQ_TARGET_FACING_CASTER) &&
             !unit->HasInArc(static_cast<float>(M_PI), bot)))
            rows &= ~CcOptionBit(index);
    }
    return rows;
}

// What PickCc asks about the unit itself. holds: it is the healer of a set-up and `ready` the one row for him
CcPickInput CcInputFor(Player* bot, CcBotState const& state, CcParams const& params, Unit* target, CcRowMask ready,
                       uint32 nowMs, bool holds)
{
    CcPickInput input;
    input.ReadyMask = ready;
    input.DrAsPlayer = target->GetCharmerOrOwnerPlayerOrPlayerItself() != nullptr;
    input.CreatureType = static_cast<uint8>(target->GetCreatureType());
    input.DistanceYards =
        holds && (ready & CC_SELF_AOE_ROWS) ? bot->GetExactDist(target) : bot->GetDistance(target);  // CcHoldReach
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

// The tactic (Cc, OwnCc) is on for the bot. Instances stay with their own strategies and the hold rows, also when a
// player is fought there (a charmed member)
bool CcHere(PlayerbotAI* botAI, TacticId id)
{
    if (!botAI->TacticEnabledHere(id))
        return false;

    Map const* const map = botAI->GetBot()->FindMap();
    return map && !map->IsDungeon();
}

// The control target and what it may get
struct CcTargetPick
{
    Unit* unit = nullptr;
    ControlChoice::Use use = ControlChoice::Use::Any;
    bool onMoon = false;
    CcRowMask rows = ~CC_SILENCE_ROWS;  // of these only
    bool holds = false;                 // for the set-up
};

// What the set-up of the bot's pair asks of it (TeamRead::SetupOf)
struct CcSetup
{
    ObjectGuid healer;   // empty: no set-up
    CcRowMask rows = 0;  // the row to hold him with now
    bool walks = false;  // the bot has to walk for it first
};

CcSetup CcSetupNow(PlayerbotAI* botAI)
{
    if (!TeamRead::SetsUpHere(botAI) || !Tune::Value(botAI, Tune::Key::SetupHold, true))
        return {};
    TeamRead::Setup const* const setup = TeamRead::SetupOf(botAI);
    if (!setup || !setup->call.healer)
        return {};
    return {ObjectGuid(setup->call.healer),
            setup->call.moment == SetupRules::Moment::HoldNow ? CcOptionBit(setup->row) : 0, setup->call.walk > 0.0f};
}

bool CcSilenced(Unit const* unit)
{
    return unit->HasAuraType(SPELL_AURA_MOD_SILENCE) || unit->HasAuraType(SPELL_AURA_MOD_PACIFY_SILENCE);
}

// Leaves the tree for the set-up's Cyclone, directly before the press and only for a cast that would go; the druid
// table's tree row takes the form back when the cast is over or broken off. False: no press now, `turning` when the bot
// turns to the target first
bool CcLeaveForm(PlayerbotAI* botAI, SpellInfo const* info, Unit* target, bool& turning)
{
    Player* const bot = botAI->GetBot();
    // The set-up may have ended since the choice
    if (!CcFormLeft(botAI, bot, CcSetupNow(botAI).rows))
        return false;
    // Nobody turns a bot for a spell its form forbids (PlayerbotAI::CastSpell)
    if ((info->FacingCasterFlags & SPELL_FACING_FLAG_INFRONT) && !bot->HasInArc(CAST_ANGLE_IN_FRONT, target) &&
        !bot->isMoving() && !botAI->Face(TurnGoal::At(target), TurnSnapSite::CastSpell))
    {
        turning = true;
        Steering::NoteCastTurns(botAI);
        return false;
    }
    // Range, sight, mana, the way there and back to the form
    if (druid::LeaveFormFor(botAI, "cyclone", target).empty() || !druid::CoversFormReturn(botAI, "cyclone"))
        return false;
    botAI->RemoveAura("tree of life");
    return true;
}

// The bot's own arrow is still on its way to the unit
bool CcArrowUnderway(CcBotState const& state, Unit const* unit, uint32 nowMs)
{
    return state.ArrowTarget == unit->GetGUID() && getMSTimeDiff(state.ArrowMs, nowMs) < CC_ARROW_SPRINGS_MS;
}

// An enemy player that is not held and may have an interrupt ready, as far as the bot knows, is near enough for it: to
// stop a cast of `bot`, itself or its mate
bool CcCastStopped(PlayerbotAI* botAI, Player* bot)
{
    for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("fight enemies")->Get())
    {
        Unit* const unit = botAI->GetUnit(guid);
        if (unit && unit->IsPlayer() && unit->IsInMap(bot) && unit->IsAlive() &&
            bot->GetDistance(unit) <= ControlChoice::InterruptYards(unit->getClass()) && !CcUnitControlled(unit) &&
            EnemyPicture::Foresee(botAI, unit, {EnemyPictureRules::Interrupt, 0}).chance >=
                EnemyPictureRules::Chance::Expected)
            return true;
    }
    return false;
}

// Of the rows those without a cast time now
CcRowMask CcInstantRows(Player* bot, CcBotState const& state, CcRowMask rows)
{
    for (uint8 row = 0; row < CC_OPTION_COUNT; ++row)
        if ((rows & CcOptionBit(row)) && CcCastMsNow(bot, state, static_cast<int8>(row)))
            rows &= ~CcOptionBit(row);
    return rows;
}

// The enemy player ControlChoice.h picks among "fight enemies", by what the bot sees of them. A target other than the
// bot's own is kept CC_TARGET_KEEP_MS. Outside an arena (there the moon is the plan's, CcMoonTarget) the player the
// group marked for control (`rti cc`) goes first while a control lands on it and nobody holds it. With `farther` it is
// a wish: the bot would walk so many yards for it and into its sight
CcTargetPick CcChooseTarget(PlayerbotAI* botAI, Player* bot, CcBotState& state, CcRowMask comboMask, uint32 nowMs,
                            std::optional<float> farther = std::nullopt)
{
    Group* const group = bot->GetGroup();
    ObjectGuid const skull = group ? group->GetTargetIcon(FOCUS_ICON_SKULL) : ObjectGuid::Empty;
    Unit* const current = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    // A rogue's combo points decide between a stun and damage: that is a rule of its class (class matchups)
    bool const stunsOwn = bot->getClass() != CLASS_ROGUE;
    bool const sparesDamaged = CcHere(botAI, TacticId::OwnCc) && !CcBreaksOwnNow(botAI, state, nowMs);
    std::vector<Player*> const mates = ReachRule::MembersInReach(bot);

    std::vector<Unit*> units;
    std::vector<ControlChoice::Enemy> enemies;
    std::size_t kept = ControlChoice::Choice::NONE;
    Unit* const mark = group && botAI->GetTacticContext() != TacticContext::Arena
                           ? botAI->GetAiObjectContext()->GetValue<Unit*>("rti cc target")->Get()
                           : nullptr;
    std::size_t marked = ControlChoice::Choice::NONE;
    CcSetup const setup = CcSetupNow(botAI);
    std::size_t first = ControlChoice::Choice::NONE;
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
        enemy.claimed = GroupClaims::SeenControl(botAI, unit).claimed || CcTeamCastingCcAt(bot, guid) ||
                        CcArrowUnderway(state, unit, nowMs);
        enemy.leftAlone = enemy.ownTarget ? !stunsOwn : guid == skull;
        enemy.healthPct = static_cast<uint8>(unit->GetHealthPct());
        if (guid == setup.healer)
        {
            // There a silence holds him as any control does, whoever pressed it and at what
            enemy.held = enemy.held || CcSilenced(unit);
            enemy.claimed = enemy.claimed || GroupClaims::SeenSilence(botAI, unit);
            if (setup.rows)
                first = enemies.size();
        }
        if (guid == state.CcTarget && FocusBefore(nowMs, state.CcTargetUntilMs))
            kept = enemies.size();
        if (unit == mark && !enemy.held && !enemy.claimed)
            marked = enemies.size();
        units.push_back(unit);
        enemies.push_back(enemy);
    }

    auto const lands = [&](std::size_t index, ControlChoice::Use use)
    {
        Unit* const unit = units[index];
        // The control the bot is on its way with goes on nobody else
        CcRowMask const others = ~CC_SILENCE_ROWS & ~(setup.walks ? setup.rows : 0);
        CcRowMask const ready = state.ReadyMask & (index == first ? setup.rows : others);
        CcRowMask const usable = CcRowsFor(CcComboRowsOn(bot, state, ready, comboMask, unit), use);
        CcRowMask const rows = CcRowsThatTake(usable, bot, state, unit);
        if (!rows || CcImmuneAll(unit))
            return false;

        CcPickInput input = CcInputFor(bot, state, state.Params, unit, rows, nowMs, index == first);
        input.TeamDotOn = use == ControlChoice::Use::Solid;
        input.DistanceYards = std::max(0.0f, input.DistanceYards - farther.value_or(0.0f));
        return PickCc(input, state.Spells, state.Params) != CC_NO_ROW && (farther || Steering::SeesToAct(bot, unit));
    };
    if (marked != ControlChoice::Choice::NONE)
    {
        ControlChoice::Use const use = enemies[marked].teamDot ? ControlChoice::Use::Solid : ControlChoice::Use::Any;
        if (lands(marked, use))
            return CcTargetPick{units[marked], use, false};
    }

    ControlChoice::Choice const choice = ControlChoice::Choose(enemies, kept, lands, ControlChoice::WEIGHTS, first);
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
    CcTargetPick pick{units[choice.index], ControlChoice::UseOf(enemies[choice.index]), false};
    if (choice.index == first)
    {
        pick.rows = setup.rows;
        pick.holds = true;
    }
    return pick;
}

// The team's CC target of the plan: the moon in an arena (DT.1: the group's icon). False without one; a moon that is
// set but out of reach, or that a mate is controlling already, is true with no unit
bool CcMoonTarget(PlayerbotAI* botAI, Player* bot, CcTargetPick& pick)
{
    Group* const group = bot->GetGroup();
    if (!group || botAI->GetTacticContext() != TacticContext::Arena)
        return false;

    ObjectGuid const moon = group->GetTargetIcon(FOCUS_ICON_MOON);
    if (moon.IsEmpty())
        return false;

    Unit* const unit = botAI->GetUnit(moon);
    pick.onMoon = unit && unit->IsInMap(bot) && unit->IsAlive() && bot->IsValidAttackTarget(unit) &&
                  !GroupClaims::SeenControl(botAI, unit).claimed && !CcTeamCastingCcAt(bot, moon);
    pick.unit = pick.onMoon ? unit : nullptr;
    return true;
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

}  // namespace

void CcSetupControls(PlayerbotAI* botAI, Player* of, Unit* healer, bool mateOn, SetupRules::Own& own)
{
    PlayerbotAI* const ofAI = GET_PLAYERBOT_AI(of);
    if (!ofAI || !CcTacticActs(ofAI) || CcImmuneAll(healer) || CcHealerNeeded(botAI, of))
        return;
    CcBotState const& state = ofAI->GetTactics().GetCcState();
    if (!state.TableBuilt || !state.KnownMask)
        return;

    uint32 const nowMs = getMSTime();
    CcBotState const& seen = botAI->GetTactics().GetCcState();
    bool const ownTarget = own.fights == healer->GetGUID().GetRawValue();
    CcRowMask rows = CcRowsFor(state.KnownMask, ownTarget ? ControlChoice::Use::Stay : ControlChoice::Use::Any);
    if (of == botAI->GetBot() && FocusBefore(nowMs, state.FailedUntilMs))
        rows &= ~state.FailedMask;
    rows = CcRowsThatTake(rows, of, state, healer);
    bool const solid = !ownTarget && (mateOn || CcTeamDotOn(healer, of));
    std::array<uint8, CC_DR_GROUP_COUNT> levels{};
    if (seen.Params.DrAware)
        levels = seen.Memory.Levels(healer->GetGUID().GetRawValue(), nowMs);
    std::optional<bool> stopped;
    for (uint8 index = 0; index < CC_OPTION_COUNT; ++index)
    {
        CcOption const& option = CC_OPTIONS[index];
        CcSpellData const& spell = state.Spells[index];
        if (!(rows & CcOptionBit(index)) || option.NeedsStealth || !spell.Valid || spell.Group >= CC_DR_GROUP_COUNT ||
            (!CcKindLosesControl(option.Kind) && option.Kind != CcKind::Silence) ||
            (solid && (option.BreaksOnDamage || spell.DamageInterrupts)))
            continue;
        SpellInfo const* const info = sSpellMgr->GetSpellInfo(state.KnownSpell[index]);
        // A finisher's points are on the one who is fought
        if (!info || info->NeedsComboPoints() ||
            (!CcFormLeft(ofAI, of, CcOptionBit(index)) && !CcFormTakes(of, info)) || !CanPayNow(of, info))
            continue;
        uint32 const castMs = CcCastMsNow(of, state, static_cast<int8>(index));
        if (castMs && !stopped)
            stopped = CcCastStopped(botAI, of);
        if (castMs && *stopped)
            continue;
        SetupRules::Control control;
        control.row = index;
        control.lengthS = static_cast<float>(ExpectedMs(spell, levels[spell.Group], true)) / 1000.0f;
        control.reach = CcHoldReach(of, state, static_cast<int8>(index), healer);
        control.castS = static_cast<float>(castMs) / 1000.0f;
        if (of->GetSpellHistory()->HasCooldown(info))
            control.readyS = static_cast<float>(of->GetSpellHistory()->GetRemainingCooldown(info)) / 1000.0f;
        own.Add(control);
    }
}

ObjectGuid CcSetupHealer(PlayerbotAI* botAI) { return CcSetupNow(botAI).healer; }

bool CcTacticActs(PlayerbotAI* botAI) { return CcHere(botAI, TacticId::Cc) && CcKnownAtSkill(botAI); }

bool CcOldActionName(std::string_view name, bool crowdControlAction)
{
    auto const& names = crowdControlAction ? std::span<std::string_view const>(OldCcSpellActions)
                                           : std::span<std::string_view const>(OldCcOtherActions);
    return std::find(names.begin(), names.end(), name) != names.end();
}

float TacticCcMultiplier::GetValue(Action* action)
{
    // A fight against creatures ends at the context, most actions at the cached lookup
    if (action == nullptr || !botAI->TacticEnabledHere(TacticId::Cc) || !IsOldCcAction(action) || !CcTacticActs(botAI))
        return 1.0f;

    // The tactic controls players; a creature stays with the hold rows
    Unit* const target = action->GetTarget();
    return target && !target->GetCharmerOrOwnerPlayerOrPlayerItself() ? 1.0f : 0.0f;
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
}

void TacticCcStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    triggers.push_back(new TriggerNode("cc ready", {NextAction("team cc", TeamCcRelevance)}));
    triggers.push_back(new TriggerNode("team hold far", {NextAction("reach team hold", TeamHoldWayRelevance)}));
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
    // Every bot's target picks ask: a bot without the tactic gets no state of its own for it
    static std::vector<ObjectGuid> const NONE;
    if (!CcHere(botAI, TacticId::OwnCc))
        return NONE;

    CcBotState& state = botAI->GetTactics().GetCcState();
    uint32 const nowMs = getMSTime();
    // 0: no moment stored; to FocusBefore it lies ahead once the server has run for 24.9 days
    if (state.ExcludedUntilMs && FocusBefore(nowMs, state.ExcludedUntilMs))
        return state.Excluded;

    state.ExcludedUntilMs = nowMs + CC_EXCLUDE_REFRESH_MS;
    state.Excluded.clear();
    Player* const bot = botAI->GetBot();
    // The skill model (CcBreaksOwnNow): below the known skill, or in the own-break window, the bot breaks it
    bool const breaksOwn = CcBreaksOwnNow(botAI, state, nowMs);
    if (breaksOwn)
        return state.Excluded;

    // What the bot fights: its attackers, its target and the skull (what the target picks read)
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
    return CcHere(botAI, TacticId::OwnCc) && CcTargetKeptOut(botAI, AI_VALUE(Unit*, "current target"));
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
    context->GetValue<PetRules::SentOrder>("pet attack order")->Reset();

    context->GetValue<Unit*>("current target")->Set(nullptr);
    bot->SetSelection(ObjectGuid::Empty);
    // The target picks run again at once, without the held enemy
    context->GetValue<Unit*>("dps target")->Reset();
    context->GetValue<Unit*>("enemy player target")->Reset();
    return true;
}

bool CcReadyTrigger::IsActive()
{
    if (!CcHere(botAI, TacticId::Cc))
        return false;

    CcBotState& state = botAI->GetTactics().GetCcState();
    uint32 const nowMs = getMSTime();
    if (state.PickUntilMs && FocusBefore(nowMs, state.PickUntilMs))
        return state.PickRow != CC_NO_ROW;

    state.PickUntilMs = nowMs + CC_READY_REFRESH_MS;
    state.PickRow = CC_NO_ROW;
    Player* const bot = botAI->GetBot();
    if (!bot->IsAlive() || bot->IsNonMeleeSpellCast(false, false, true) ||
        !botAI->GetTactics().TacticActive(TacticId::Cc))
    {
        state.ReadySinceMs = 0;
        return false;
    }

    CcRefreshTable(bot, state, nowMs);
    CcRowMask comboMask = 0;
    CcSetup const setup = CcSetupNow(botAI);
    CcRowMask ready =
        CcReadyRows(bot, state, nowMs, CcFormLeft(botAI, bot, setup.rows), comboMask) & (~CC_SILENCE_ROWS | setup.rows);
    // On the move only what goes at once, but the walk on free feet ends for a cast bar, and every walk for the hold of
    // a set-up; a wait that has begun goes on
    if (ready && bot->isMoving() && !Steering::WalkEndsForControl(botAI))
    {
        ready = CcInstantRows(bot, state, ready) | (ready & setup.rows);
        if (!ready)
            return false;
    }
    // Under an enemy's interrupt too: a stopped cast locks the school out
    if (ready && CcCastStopped(botAI, bot))
        ready = CcInstantRows(bot, state, ready);
    state.ReadyMask = ready;
    CcParams const& params = state.Params;
    CcTargetPick pick;
    if (ready && !CcMoonTarget(botAI, bot, pick))
        pick = CcChooseTarget(botAI, bot, state, comboMask, nowMs);
    Unit* const ccTarget = pick.unit;
    bool const onMoon = pick.onMoon;
    if (!ccTarget)
    {
        state.ReadySinceMs = 0;
        return false;
    }

    // A wrong-target window: the CC goes on the bot's own target instead (whoever is near; low skill). A set-up has its
    // one draw already, and the mate counts on the hold
    Unit* const current = AI_VALUE(Unit*, "current target");
    Unit* target = ccTarget;
    if (!pick.holds && CcWrongTarget(params, bot->GetGUID().GetCounter(), nowMs) && current && current != ccTarget &&
        current->IsAlive() && bot->IsValidAttackTarget(current))
    {
        target = current;
        pick.use = ControlChoice::Use::Any;
    }

    // No CC on a target immune to all (cyclone, banish, a bubble); a root on it is seen in PickCc (no root on top,
    // the loss-of-control rows still go)
    ready = CcRowsFor(CcComboRowsOn(bot, state, ready & pick.rows, comboMask, target), pick.use);
    ready = onMoon ? CcRowsAtPlace(ready, target) : CcRowsThatTake(ready, bot, state, target);
    // Nor on a controlled one, whoever controls it
    if (!ready || CcImmuneAll(target) || CcUnitControlled(target) || CcArrowUnderway(state, target, nowMs))
    {
        state.ReadySinceMs = 0;
        return false;
    }

    // A patient bot holds a ready CC for the kill window: its own target low; not what helps to kill the
    // own target itself
    if (!state.ReadySinceMs)
        state.ReadySinceMs = nowMs;

    bool const killWindow =
        current && current != target && current->IsAlive() && current->GetHealthPct() <= CC_KILL_WINDOW_PCT;
    bool const holdable = pick.use != ControlChoice::Use::Stay && !pick.holds;
    if ((holdable && CcHolds(params, nowMs - state.ReadySinceMs, killWindow)) || CcHealerNeeded(botAI, bot))
        return false;

    CcPickInput input = CcInputFor(bot, state, params, target, ready, nowMs, pick.holds);
    input.ControlOnly = onMoon && target == ccTarget;
    input.TeamDotOn = pick.use == ControlChoice::Use::Solid;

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

    int8 const row = PickCc(input, state.Spells, params);
    if (row == CC_NO_ROW)
        return false;

    if (!Steering::SeesToAct(bot, target))
        return false;

    state.PickRow = row;
    state.PickTarget = target->GetGUID();
    state.PickHolds = pick.holds;
    return true;
}

// The trigger's tests in its order, without reach and sight; a change there belongs here too
CcWished CcWish(PlayerbotAI* botAI, float farther, bool underway)
{
    BotTactics& tactics = botAI->GetTactics();
    CcBotState const& kept = tactics.GetCcState();
    Player* const bot = botAI->GetBot();
    if (!kept.TableBuilt || !kept.KnownMask || !bot->IsAlive() || !CcHere(botAI, TacticId::Cc) ||
        !tactics.TacticActive(TacticId::Cc))
        return {};

    // The shared helpers note what they find in the state: here in a copy
    CcBotState state = kept;
    uint32 const nowMs = getMSTime();
    if (underway)
        state.FailedMask = 0;

    CcRowMask comboMask = 0;
    CcSetup const setup = CcSetupNow(botAI);
    CcRowMask ready =
        CcReadyRows(bot, state, nowMs, CcFormLeft(botAI, bot, setup.rows), comboMask) & (~CC_SILENCE_ROWS | setup.rows);
    if (ready && CcCastStopped(botAI, bot))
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

    // The same choice as the trigger's, or the bot would walk for an enemy it then leaves alone
    state.ReadyMask = ready;
    CcTargetPick pick;
    if (!CcMoonTarget(botAI, bot, pick))
    {
        // First what the trigger itself takes from here, then one in reach out of sight, then one the walk brings near
        for (std::optional<float> const more : {std::optional<float>{}, std::optional{0.0f}, std::optional{farther}})
        {
            // A look that finds nobody lets go of the target the trigger keeps
            state.CcTarget = kept.CcTarget;
            pick = CcChooseTarget(botAI, bot, state, 0, nowMs, more);
            if (pick.unit)
                break;
        }
    }
    Unit* const target = pick.unit;
    CcParams const& params = state.Params;
    if (!target || (!pick.holds && CcWrongTarget(params, bot->GetGUID().GetCounter(), nowMs)) || CcImmuneAll(target) ||
        CcUnitControlled(target) || CcArrowUnderway(state, target, nowMs) || CcHealerNeeded(botAI, bot))
        return {};

    ready = CcRowsFor(ready & pick.rows, pick.use);
    ready = pick.onMoon ? CcRowsAtPlace(ready, target) : CcRowsThatTake(ready, bot, state, target);
    if (!ready)
        return {};

    Unit* const current = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    bool const killWindow =
        current && current != target && current->IsAlive() && current->GetHealthPct() <= CC_KILL_WINDOW_PCT;
    if (!underway && pick.use != ControlChoice::Use::Stay && !pick.holds &&
        CcHolds(params, state.ReadySinceMs ? nowMs - state.ReadySinceMs : 0, killWindow))
        return {};

    CcPickInput input = CcInputFor(bot, state, params, target, ready, nowMs, pick.holds);
    input.ControlOnly = pick.onMoon;
    input.TeamDotOn = pick.use == ControlChoice::Use::Solid;

    // A row that reaches the target already is the one the trigger would pick
    int8 row = PickCc(input, state.Spells, params);
    float const between = bot->GetExactDist(target) - input.DistanceYards;
    if (row == CC_NO_ROW)
    {
        // Only a row the walk brings into reach, not a better one of short range
        input.DistanceYards = std::max(0.0f, input.DistanceYards - farther);
        row = PickCc(input, state.Spells, params);
    }

    if (row == CC_NO_ROW)
        return {};

    return {target->GetGUID(), state.KnownSpell[row], CcReachOf(state, row) + between};
}

CcHoldPart CcHoldNow(PlayerbotAI* botAI)
{
    CcSetup const setup = CcSetupNow(botAI);
    Player* const bot = botAI->GetBot();
    Unit* const healer = setup.rows && CcHere(botAI, TacticId::Cc) && botAI->GetTactics().TacticActive(TacticId::Cc)
                             ? botAI->GetUnit(setup.healer)
                             : nullptr;
    if (!healer)
        return {};
    TeamRead::Setup const* const read = TeamRead::SetupOf(botAI);
    CcBotState const& state = botAI->GetTactics().GetCcState();
    int8 const row = static_cast<int8>(read->row);
    float const between = bot->GetExactDist(healer) - bot->GetDistance(healer);
    CcHoldPart part;
    part.Target = setup.healer;
    part.SpellId = state.KnownSpell[row];
    part.ReachYards = CcHoldReach(bot, state, row, healer) + between;
    part.WalkYards = read->call.walk;
    part.Row = row;
    return part;
}

bool TeamHoldFarTrigger::IsActive()
{
    return !botAI->GetBot()->IsNonMeleeSpellCast(false, false, true) && CcHoldNow(botAI).WalkYards > 0.0f &&
           !PlayerbotAI::IsHeal(botAI->GetBot());
}

Unit* ReachTeamHoldAction::GetTarget() { return botAI->GetUnit(CcHoldNow(botAI).Target); }

bool ReachTeamHoldAction::isUseful()
{
    // The walk on free feet gives way, cover from a cast does not
    return (!Steering::StandHolds(botAI) || Steering::WalkEndsForControl(botAI)) &&
           !botAI->HasStrategy("stay", botAI->GetState()) && !bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL) &&
           CcHoldNow(botAI).WalkYards > 0.0f;
}

bool ReachTeamHoldAction::Execute(Event /*event*/)
{
    constexpr float SPARE_YARDS = 2.0f;  // [E] so far within the control's reach: the healer may walk on
    CcHoldPart const part = CcHoldNow(botAI);
    Unit* const healer = botAI->GetUnit(part.Target);
    if (!healer)
        return false;
    CcBotState& state = botAI->GetTactics().GetCcState();
    refusal = Refusal::None;
    if (ReachCombatTo(healer, std::max(CcHoldReach(bot, state, part.Row, healer) - SPARE_YARDS, 0.0f)))
        return true;
    if (refusal == Refusal::Duplicate || refusal == Refusal::Waiting)
        return bot->isMoving();
    // No way there: the hold is the mate's, or another control's
    if (refusal == Refusal::Mesh || refusal == Refusal::NoLos)
        CcWaitRow(state, part.Row, CC_FAILED_BACKOFF_MS);
    return false;
}

Unit* TeamCcAction::GetTarget()
{
    CcBotState& state = botAI->GetTactics().GetCcState();
    return state.PickTarget.IsEmpty() ? nullptr : botAI->GetUnit(state.PickTarget);
}

bool TeamCcAction::isUseful() { return botAI->GetTactics().GetCcState().PickRow != CC_NO_ROW; }

uint32 TeamCcAction::SpellId() const
{
    CcBotState const& state = botAI->GetTactics().GetCcState();
    return state.PickRow == CC_NO_ROW ? 0 : state.KnownSpell[state.PickRow];
}

bool TeamCcAction::isPossible()
{
    CcBotState& state = botAI->GetTactics().GetCcState();
    Unit* const target = GetTarget();
    uint32 const spellId = SpellId();
    if (!target || !spellId)
        return false;
    Player* const bot = botAI->GetBot();
    SpellInfo const* const info = sSpellMgr->GetSpellInfo(spellId);
    bool const global = bot->GetSpellHistory()->HasGlobalCooldown(info);
    // The hold of a set-up ends every walk for its cast bar; that on free feet ends by itself. Who is still on his way
    // to his target goes there first
    if (state.PickHolds && !global && bot->isMoving() && Steering::MoveBreaks(info, info->CalcCastTime(bot)) &&
        !Steering::WalkEndsForControl(botAI) && !Steering::FightWalkFirst(botAI) && !Steering::LeadDue(botAI, info))
    {
        bot->StopMoving();
        Steering::FightMoveRefused(botAI, info);
    }
    if (botAI->CanCastSpell(spellId, target, true))
        return true;

    // What the bot cannot cast now must not stand in the way of its other controls. One that only the walk on free feet
    // refuses does not wait: the walk ends for it (Steering::CastWishRefused)
    if (!bot->IsNonMeleeSpellCast(false, false, true) && !global &&
        !(bot->isMoving() && Steering::WalkEndsForControl(botAI) &&
          Steering::CastsOnceItStands(botAI, spellId, target)))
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
    Unit* const target = GetTarget();
    state.PickRow = CC_NO_ROW;
    state.PickUntilMs = 0;
    if (row == CC_NO_ROW || !target)
        return false;

    SpellInfo const* const spell = sSpellMgr->GetSpellInfo(state.KnownSpell[row]);
    bool turning = false;
    if (spell && (CC_CYCLONE_ROW & CcOptionBit(row)) && bot->GetShapeshiftForm() == FORM_TREE &&
        !CcFormTakes(bot, spell) && !CcLeaveForm(botAI, spell, target, turning))
        return turning && state.PickHolds && botAI->GetTactics().GetTurnState().Active();

    // The trap row casts the trap spell (it goes down at the hunter's feet; the row's reach is 5 yd). G4d-c: the CC
    // immune line (PlayerbotAI::CastSpell) names a cast of this action as the tactic's
    state.TeamCcCasting = true;
    bool const cast = botAI->CastSpell(state.KnownSpell[row], target);
    state.TeamCcCasting = false;
    if (!cast)
    {
        // Refused before the core saw it: the bot still walks or turns to the target (PlayerbotAI::CastSpell). The next
        // try goes out. Who turns for the hold of a set-up presses nothing else meanwhile, or that press takes the
        // global cooldown and turns him back to his target
        if (botAI->LastPrepareResult() < 0)
            return state.PickHolds && botAI->GetTactics().GetTurnState().Active();

        CcWaitRow(state, row, CC_FAILED_BACKOFF_MS);
        return false;
    }

    // Cast at a place, so the press itself claims nothing: the mates and the bot leave the unit alone until it springs
    if (row == CC_ARROW_ROW)
    {
        state.ArrowTarget = target->GetGUID();
        state.ArrowMs = getMSTime();
        GroupClaims::WriteControl(botAI, target, state.Spells[row].AuraSpellId, CC_ARROW_SPRINGS_MS);
    }

    // G4d: one line per cast (the run counts the casts per spell; the records' cc.cast counts per DR group)
    if (sLog->ShouldLog("playerbots", LogLevel::LOG_LEVEL_TRACE))
    {
        SpellInfo const* const info = sSpellMgr->GetSpellInfo(state.KnownSpell[row]);
        uint8 const group = state.Spells[row].Group;
        LOG_TRACE("playerbots", "CC cast: {} {} ({}, row {} {}) on {} group {} ({}), ok at {} ms", bot->GetName(),
                  info && info->SpellName[0] ? info->SpellName[0] : "?", state.KnownSpell[row], CC_OPTIONS[row].Action,
                  CC_OPTIONS[row].SpellId, target->GetName(),
                  group < PVPTEST_DR_GROUP_COUNT ? PVPTEST_DR_GROUP_NAMES[group] : "?", group, getMSTime());
    }

    state.ReadySinceMs = 0;
    ++state.Casts;
    botAI->GetTactics().NoteTacticUse(TacticId::Cc);
    return true;
}
