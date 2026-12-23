/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ControlStrategy.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <fstream>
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
#include "CcState.h"
#include "CombatTarget.h"
#include "ControlAuras.h"
#include "ControlChoice.h"
#include "ControlWindow.h"
#include "EnemyPicture.h"
#include "FocusBasics.h"
#include "GenericSpellActions.h"
#include "Group.h"
#include "GroupClaimsBot.h"
#include "GroupIntentsBot.h"
#include "Live.h"
#include "MatchTrace.h"
#include "MatchTraceRules.h"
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
#include "SurvivalPick.h"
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
// Other rogue, paladin and priest CC (blind, sap, hammer of justice, psychic scream, ...) belong to class rotations and
// stay; "team cc" casts them on the CC target.
// G4d fix: Action::getName() is the action's own name, not its creator's name. The CastCrowdControlSpellAction
// classes (CastPolymorphAction, CastCycloneCcAction, CastHibernateCcAction, CastEntanglingRootsCcAction,
// CastFearOnCcAction, CastBanishOnCcAction) are named by their spell; the hunter's CastScareBeastCcAction (CFK6:
// named by its spell, as its plain sibling) "scare beast" and CastFreezingTrap (made by both "freezing trap" and
// "freezing trap on cc") "freezing trap".
// The druid's plain CastHibernateAction and CastEntanglingRootsAction (balance, kiting) share the spell names of the
// cc ones but are no CastCrowdControlSpellAction: they stay (CcOldActionName, IsOldCcAction)
constexpr std::array<std::string_view, 7> OldCcSpellActions = {"polymorph", "cyclone", "hibernate", "entangling roots",
                                                               "fear",      "banish",  "repentance"};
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

// The rows the bot can start now: known, off cooldown, not waiting after a failed cast, a finisher with combo points
// on some target (comboMask; CcComboRowsOn keeps it only with points on the CC target), a spell with Stances only in a
// form the core accepts (G4d: bash in bear form, maim in cat form; the bot does not shift for a CC, and a failed cast
// would back the row off). The test holds for every such row: sap and cheap shot need stealth (PickCc's NeedsStealth
// already asked for it; Shadow Dance's IGNORE_SHAPESHIFT is not honoured), hibernate is not ready in a feral form;
// psychic scream and shackle undead carry ALLOW_WHILE_NOT_SHAPESHIFTED and stay ready
// Trial x3: 1, a druid leaves any form for a control; 2, only the tree's
bool CcLeavesForm(Player* bot)
{
    uint32 const mode = Tune::Value(GET_PLAYERBOT_AI(bot), Tune::Key::Try3, 0u);
    if (mode == 2 && bot->GetShapeshiftForm() == FORM_TREE)
    {
        // while nobody is hurt
        std::vector<Player*> const mates = ReachRule::MembersInReach(bot);
        return std::none_of(mates.begin(), mates.end(),
                            [](Player* mate) { return mate->IsAlive() && mate->GetHealthPct() < 80.0f; });
    }
    return mode == 1;
}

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
        if (!info || (info->CheckShapeshift(bot->GetShapeshiftForm()) != SPELL_CAST_OK &&
                      (info->Stances || !CcLeavesForm(bot))))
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

// The form keeps the bot from casting it
bool CcFormBlocks(Player* bot, uint32 spellId)
{
    SpellInfo const* const info = sSpellMgr->GetSpellInfo(spellId);
    return info && info->CheckShapeshift(bot->GetShapeshiftForm()) != SPELL_CAST_OK;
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

// Without the rows the unit is immune to now (a stun into Bladestorm): such a cast is refused, and the target would
// stand in the way of another one
CcRowMask CcRowsThatTake(CcRowMask rows, CcBotState const& state, Unit* unit)
{
    for (uint8 index = 0; index < CC_OPTION_COUNT; ++index)
    {
        if (!(rows & CcOptionBit(index)))
            continue;

        SpellInfo const* const info = sSpellMgr->GetSpellInfo(state.KnownSpell[index]);
        SpellInfo const* const aura = sSpellMgr->GetSpellInfo(state.Spells[index].AuraSpellId);
        if (!info || unit->IsImmunedToSpell(info) || (aura && unit->IsImmunedToSpell(aura)))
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

// The control target and what it may get
struct CcTargetPick
{
    Unit* unit = nullptr;
    ControlChoice::Use use = ControlChoice::Use::Any;
    bool onMoon = false;
    uint32 dispels = 0;  // CcPickInput::DispelMask
    bool chain = false;  // the healer to shut out: one control after the other
    CcRowMask saved = 0;  // the rows that wait for the window
    ControlChoice::Purpose purpose = ControlChoice::Purpose::None;
};

// The rows that wait for the window: with a reserve of 1 all that have a cooldown, with one of 0 none. On the healer
// each control also costs its diminishing return
CcRowMask CcSavedRows(CcBotState const& state, float reserve, bool onHealer)
{
    CcRowMask saved = 0;
    if (reserve <= 0.0f)
        return saved;
    for (uint8 index = 0; index < CC_OPTION_COUNT; ++index)
        if ((state.ReadyMask & CcOptionBit(index)) &&
            ControlWindow::Precious(state, index) + (onHealer ? 0.3f : 0.0f) > 1.0f - reserve)
            saved |= CcOptionBit(index);
    return saved;
}

// Trial: why a bot with a ready control does not press it, counted by class, role and talent tree; written to the file
// that LAB_CONTROL_WHY names. Never for a landing
enum class CcIdle : uint8
{
    Busy,
    NoneReady,
    NoEnemy,
    Taken,
    Immune,
    Hit,
    Short,
    Far,
    Sight,
    Held,
    Waits,
    Healing,
    NoRow,
    Chain,
    Picked,
    Gcd,
    Moving,
    Cannot,
    Able,
    Failed,
    Cast,
    Max
};

void CcNoteIdle(Player* bot, CcIdle why)
{
    static char const* const path = std::getenv("LAB_CONTROL_WHY");
    if (!path || !bot->IsAlive() || !bot->InArena())
        return;
    static char const* const names[] = {"busy", "noneready", "noenemy", "taken",  "immune", "hit",    "short",
                                        "far",  "sight",     "held",    "waits",  "healing", "norow", "chain",
                                        "picked", "gcd",     "moving",  "cannot", "able",   "failed", "cast"};
    static std::array<std::array<std::atomic<uint32>, static_cast<std::size_t>(CcIdle::Max)>, 48> counts{};
    static std::atomic<uint32> writtenMs{0};
    ++counts[bot->getClass() * 4 + std::min<uint8>(AiFactory::GetPlayerSpecTab(bot), 3)][static_cast<std::size_t>(why)];
    uint32 last = writtenMs;
    uint32 const nowMs = getMSTime();
    if (nowMs - last < 20000 || !writtenMs.compare_exchange_strong(last, nowMs))
        return;
    std::ofstream file(path);
    for (std::size_t spec = 0; spec < counts.size(); ++spec)
    {
        file << spec;
        for (std::size_t word = 0; word < counts[spec].size(); ++word)
            file << ' ' << names[word] << '=' << counts[spec][word];
        file << '\n';
    }
}

constexpr uint8 HURT_PCT = 70;            // [E] a heal on one below it is worth stopping
constexpr uint32 ENDS_IN_MS = 900;        // [E] a cast with less left is about to end
constexpr uint32 LONG_CAST_MS = 1900;     // [E] a cast of so long is worth stopping for its damage
constexpr float PRESSED_S = 8.0f;         // one of ours who lives no longer is in trouble (survival, VR)
constexpr float PROTECTED = 0.4f;         // a strong defence runs on it

// What a control of the enemy would be for
void CcReadPurposes(PlayerbotAI* botAI, Player* bot, Unit* unit, std::vector<Player*> const& mates,
                    CcWindow const& window, ControlChoice::Enemy& enemy)
{
    using namespace EnemyPictureRules;
    enemy.victim = window.Open() ? window.Victim == unit->GetGUID()
                                 : enemy.ownTarget && enemy.healthPct <= ControlChoice::KILL_PCT;
    // The victim has an answer that a stun stops, or another enemy may protect the victim from outside
    std::uint32_t const answers = Defence | Immunity | Escape;
    auto const has = [&](Ask const& ask) { return EnemyPicture::Foresee(botAI, unit, ask).chance; };
    if (enemy.victim)
        enemy.saves = has({answers, 0, Whom::Itself}) >= Chance::Expected &&
                      has({answers, 0, Whom::Itself}) > has({answers, Stun, Whom::Itself});
    else if (window.Open() && window.Victim != unit->GetGUID())
        enemy.saves = has({Defence | Immunity, 0, Whom::Mate}) >= Chance::Expected;
    enemy.bursts = EnemyPicture::ShownBurst(botAI, unit);
    switch (has({BreakControl, 0, Whom::Itself}))
    {
        case Chance::Ready:
            enemy.wayOut = 1.0f;
            break;
        case Chance::Expected:
            enemy.wayOut = 0.8f;
            break;
        case Chance::MayBe:
            enemy.wayOut = 0.4f;
            break;
        default:
            break;
    }

    if (EnemyPicture::Cast const cast = EnemyPicture::RunningCast(botAI, unit); cast.info && cast.castMs)
    {
        Unit* const on = cast.target ? botAI->GetUnit(cast.target) : unit;
        bool const heal = cast.info->HasEffect(SPELL_EFFECT_HEAL);
        bool const ours = on && on->IsPlayer() && bot->IsInSameRaidWith(on->ToPlayer());
        enemy.heavy = heal ? on && on->GetHealthPct() < HURT_PCT
                           : ours && IsPvpTestCcGroup(static_cast<uint32>(
                                         GetDiminishingReturnsGroupForSpell(GetCcAuraSpell(cast.info), false)));
        enemy.ending = cast.castMs <= cast.elapsedMs + ENDS_IN_MS &&
                       (enemy.heavy || (!heal && cast.castMs >= LONG_CAST_MS));
    }

    // Whom it attacks, and how soon that one dies (survival's reading)
    if (enemy.healer)
        return;
    for (Player* const mate : mates)
    {
        if (!mate->IsAlive() || (unit->GetVictim() != mate && unit->GetTarget() != mate->GetGUID()) ||
            (mate != bot && GroupIntents::ProtectedByMate(botAI, mate)) ||
            Survival::Protected(mate, Survival::PhysicalShare(botAI, mate)) >= PROTECTED)
            continue;

        enemy.urgency = std::max(enemy.urgency, 1.0f - Live::Of(botAI, mate).liveS / PRESSED_S);
    }
}

constexpr uint32 CC_CANNOT_MS = 700;  // a row that cannot be cast now waits this long

// The time before the end of the team's control at which a bot turns to the next one
constexpr uint32 CC_CHAIN_LOOK_MS = 3000;

// Trial: why the bot has no control for the healer now, at most once in WHY_MS in the trace. The names are
// MatchTraceRules::WHY_NAMES
enum class CcWhy : uint8
{
    Gone,
    Claimed,
    Sight,
    Held,      // for longer than CC_CHAIN_LOOK_MS
    HeldElse,  // by nobody of the team
    Immune,
    NoneReady,
    RowsImmune,
    Far,
    Hit,   // damage would break what is ready
    Short  // diminished
};

// In an open window: whether the bot has the next control for the healer to shut out
bool CcShutOut(PlayerbotAI* botAI, Player* bot, CcBotState& state, CcParams const& params, CcRowMask comboMask,
               uint32 nowMs, CcTargetPick& pick)
{
    constexpr uint32 WHY_MS = 1000;
    CcWindow const& window = state.Window;
    Unit* const unit = botAI->GetUnit(window.ShutOut);
    auto const no = [&](CcWhy why)
    {
        if (unit && MatchTrace::Runs(bot) && !FocusBefore(nowMs, state.Scratch[7] + WHY_MS))
        {
            state.Scratch[7] = nowMs;
            MatchTrace::OnClaim(bot, MatchTraceRules::WHYS_FROM + static_cast<uint8>(why), unit->GetGUID(), 0);
        }
        return false;
    };
    if (!unit || !unit->IsInMap(bot) || !unit->IsAlive())
        return no(CcWhy::Gone);
    if (GroupClaims::SeenControl(botAI, unit).claimed || CcTeamCastingCcAt(bot, window.ShutOut))
        return no(CcWhy::Claimed);
    if (!bot->IsWithinLOSInMap(unit))
        return no(CcWhy::Sight);

    uint32 leftMs = 0;
    uint32 elapsedMs = 0;
    uint8 group = 0;
    bool const held = CcUnitControlled(unit);
    bool const cycloned = CcImmuneAll(unit) && CcImmuneOnlyByCyclone(unit);
    if ((held || cycloned) && !CcTeamControlAura(unit, bot, leftMs, elapsedMs, group))
        return no(CcWhy::HeldElse);
    if (leftMs > CC_CHAIN_LOOK_MS)
        return no(CcWhy::Held);
    if (CcImmuneAll(unit) && !cycloned)
        return no(CcWhy::Immune);

    std::vector<Player*> const mates = ReachRule::MembersInReach(bot);
    // Trial x4: the mates turn away from it in the window, so only what runs on it counts
    bool const hit = CcTeamDotOn(unit, bot) ||
                     (Tune::Value(botAI, Tune::Key::Try4, 0.0f) <= 0.0f && std::any_of(mates.begin(), mates.end(),
                                 [&](Player* mate) { return mate != bot && mate->GetTarget() == window.ShutOut; }));
    CcRowMask rows = state.ReadyMask & ~comboMask;
    if (!rows)
        return no(CcWhy::NoneReady);
    if (!cycloned)
        rows = CcRowsThatTake(rows, state, unit);
    if (!rows)
        return no(CcWhy::RowsImmune);
    CcPickInput input = CcInputFor(bot, state, params, unit, rows, nowMs);
    input.ControlOnly = true;
    input.TeamDotOn = hit;
    if (PickCc(input, state.Spells, params) == CC_NO_ROW)
    {
        input.TeamDotOn = false;
        if (PickCc(input, state.Spells, params) != CC_NO_ROW)
            return no(CcWhy::Hit);
        float const yards = input.DistanceYards;
        input.DistanceYards = 0.0f;
        int8 const row = PickCc(input, state.Spells, params);
        if (row == CC_NO_ROW)
            return no(CcWhy::Short);
        // A few steps for it
        float const reach = CC_OPTIONS[row].ReachYards ? static_cast<float>(CC_OPTIONS[row].ReachYards)
                                                       : state.Spells[row].RangeYards;
        if (!PlayerbotAI::IsHeal(bot) && yards - reach <= Tune::Value(botAI, Tune::Key::CcWalk, 0.0f))
        {
            state.WalkTarget = unit->GetGUID();
            state.WalkReach = std::max(reach - 2.0f, 1.0f);
        }
        return no(CcWhy::Far);
    }

    pick.unit = unit;
    pick.use = hit ? ControlChoice::Use::Solid : ControlChoice::Use::Any;
    pick.chain = true;
    pick.purpose = ControlChoice::Purpose::Healing;
    pick.saved = comboMask;
    return true;
}

// The enemy player ControlChoice.h picks among "fight enemies", by what the bot sees of them. A target other than the
// bot's own is kept CC_TARGET_KEEP_MS
CcTargetPick CcChooseTarget(PlayerbotAI* botAI, Player* bot, CcBotState& state, CcParams const& params,
                            CcRowMask comboMask, uint32 nowMs)
{
    CcWindow const& window = ControlWindow::Of(botAI);
    bool const shutsOut = window.Open() && Tune::Value(botAI, Tune::Key::CcChain, false);
    if (CcTargetPick pick; shutsOut && CcShutOut(botAI, bot, state, params, comboMask, nowMs, pick))
        return pick;
    float const reserve = Tune::Value(botAI, Tune::Key::CcReserve, 0.0f);
    bool const byPurpose = Tune::Value(botAI, Tune::Key::CcPurpose, false);

    Group* const group = bot->GetGroup();
    ObjectGuid const skull = group ? group->GetTargetIcon(FOCUS_ICON_SKULL) : ObjectGuid::Empty;
    Unit* const current = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    // A rogue's combo points decide between a stun and damage: that is a rule of its class (class matchups)
    bool const stunsOwn = bot->getClass() != CLASS_ROGUE && current &&
                          current->GetHealthPct() <= Tune::Value(botAI, Tune::Key::CcStun, 100.0f);
    ControlChoice::Weights weights;
    weights.healer = Tune::Value(botAI, Tune::Key::CcHealer, weights.healer);
    weights.healerInKill = Tune::Value(botAI, Tune::Key::CcInKill, weights.healerInKill);
    weights.ranged = Tune::Value(botAI, Tune::Key::CcRanged, weights.ranged);
    weights.casting = Tune::Value(botAI, Tune::Key::CcCasting, weights.casting);
    weights.onHealer = Tune::Value(botAI, Tune::Key::CcOnHealer, weights.onHealer);
    weights.ownFirst = Tune::Value(botAI, Tune::Key::CcOwnFirst, true);
    bool const sparesDamaged = Tune::Value(botAI, Tune::Key::CcSpare, true) &&
                               botAI->TacticEnabledHere(TacticId::OwnCc) && !CcBreaksOwnNow(botAI, state, nowMs);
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
            enemy.onHealer = enemy.onHealer || (!enemy.healer && PlayerbotAI::IsHeal(mate) &&
                                                (unit->GetVictim() == mate || unit->GetTarget() == mate->GetGUID()));
        for (Player* const mate : mates)
            enemy.mateOn = enemy.mateOn || (sparesDamaged && mate != bot && mate->GetTarget() == guid);
        enemy.teamDot = sparesDamaged && CcTeamDotOn(unit, bot);
        // Trial x8: who strikes it now counts, whatever he looks at: a pet, a mate about to turn
        if (sparesDamaged && Tune::Value(botAI, Tune::Key::Try8, 0.0f) > 0.0f)
            for (Unit* const striker : unit->getAttackers())
                enemy.mateOn = enemy.mateOn || (striker != bot && striker->GetVictim() == unit &&
                                                striker->IsWithinMeleeRange(unit) && bot->IsInRaidWith(striker));
        enemy.held = CcUnitControlled(unit);
        enemy.claimed = GroupClaims::SeenControl(botAI, unit).claimed || CcTeamCastingCcAt(bot, guid);
        enemy.leftAlone = enemy.ownTarget ? !stunsOwn : guid == skull;
        // The bots of the chain see to that one
        enemy.leftAlone = enemy.leftAlone || (shutsOut && guid == window.ShutOut);
        enemy.healthPct = static_cast<uint8>(unit->GetHealthPct());
        if (byPurpose)
            CcReadPurposes(botAI, bot, unit, mates, window, enemy);
        if (guid == state.CcTarget && FocusBefore(nowMs, state.CcTargetUntilMs))
            kept = enemies.size();
        units.push_back(unit);
        enemies.push_back(enemy);
    }

    // Who of them, free now, takes which kind of control off a friend
    std::array<uint8, 8> dispellers{};
    auto const dispelsOf = [&](std::size_t index) -> uint32
    {
        if (enemies[index].held)
            return 0;
        switch (units[index]->getClass())
        {
            case CLASS_PRIEST:
                return (1u << DISPEL_MAGIC) | (1u << DISPEL_DISEASE);
            case CLASS_PALADIN:
                return (1u << DISPEL_MAGIC) | (1u << DISPEL_DISEASE) | (1u << DISPEL_POISON);
            case CLASS_MAGE:
                return 1u << DISPEL_CURSE;
            case CLASS_DRUID:
                return (1u << DISPEL_CURSE) | (1u << DISPEL_POISON);
            case CLASS_SHAMAN:
                return (1u << DISPEL_DISEASE) | (1u << DISPEL_POISON) |
                       (enemies[index].healer ? 1u << DISPEL_CURSE : 0);
            default:
                return 0;
        }
    };
    for (std::size_t i = 0; i < units.size(); ++i)
        for (uint32 type = 0; type < dispellers.size(); ++type)
            dispellers[type] += (dispelsOf(i) >> type) & 1u;
    auto const dispelledOn = [&](std::size_t index)
    {
        uint32 mask = 0;
        for (uint32 type = 1; type < dispellers.size(); ++type)
            if (dispellers[type] > ((dispelsOf(index) >> type) & 1u))
                mask |= 1u << type;
        return mask;
    };
    bool const byTime = Tune::Value(botAI, Tune::Key::CcTime, false);
    // In the window the victim's stuns are free, the others' controls wait for the healer
    // With a purpose that matters now the reserve is there to be spent
    bool spends = false;
    bool onlyInstant = false;
    // Trial x1: no control with a cast time while an enemy near may have an interrupt ready
    bool kickable = false;
    auto const interruptYards = [&](std::size_t i)
    {
        // 2: by what the class interrupts with, 1: by how the enemy fights
        if (Tune::Value(botAI, Tune::Key::Try1, 0.0f) < 2.0f)
            return enemies[i].ranged || enemies[i].healer ? 25.0f : 6.0f;
        switch (units[i]->getClass())
        {
            case CLASS_HUNTER:
            case CLASS_PRIEST:
            case CLASS_SHAMAN:
            case CLASS_MAGE:
            case CLASS_WARLOCK:
                return 30.0f;
            default:
                return 6.0f;
        }
    };
    if (Tune::Value(botAI, Tune::Key::Try1, 0.0f) > 0.0f)
        for (std::size_t i = 0; i < units.size(); ++i)
            kickable = kickable ||
                       (!enemies[i].held &&
                        bot->GetDistance(units[i]) <= interruptYards(i) &&
                        EnemyPicture::Foresee(botAI, units[i], {EnemyPictureRules::Interrupt, 0}).chance >=
                            EnemyPictureRules::Chance::Expected);
    float const baited = Tune::Value(botAI, Tune::Key::Try7, 0.0f);
    auto const savedOn = [&](std::size_t index) -> CcRowMask
    {
        CcRowMask saved = 0;
        if (onlyInstant || kickable)
            for (uint8 row = 0; row < CC_OPTION_COUNT; ++row)
                if ((state.ReadyMask & CcOptionBit(row)) && CcCastMsNow(bot, state, static_cast<int8>(row)))
                    saved |= CcOptionBit(row);
        // Trial x7: the dear controls wait until the enemy has used its way out, but not for a pressing purpose
        if (byPurpose && baited > 0.0f && enemies[index].wayOut >= 0.8f && !enemies[index].victim &&
            enemies[index].urgency < 0.5f)
            saved |= CcSavedRows(state, baited, false);
        if (byPurpose ? spends : window.Open() && enemies[index].ownTarget)
            return saved;
        return saved | CcSavedRows(state, reserve, enemies[index].healer);
    };
    CcIdle idle = CcIdle::NoEnemy;
    auto const say = [&](CcIdle why)
    {
        if (static_cast<uint8>(why) > static_cast<uint8>(idle))
            idle = why;
        return 0.0f;
    };
    for (ControlChoice::Enemy const& enemy : enemies)
        if (ControlChoice::UseOf(enemy) == ControlChoice::Use::None)
            say(CcIdle::Taken);
    auto const lands = [&](std::size_t index, ControlChoice::Use use) -> float
    {
        Unit* const unit = units[index];
        CcRowMask const rows =
            CcRowsThatTake(CcRowsFor(CcComboRowsOn(bot, state, state.ReadyMask & ~savedOn(index), comboMask, unit), use),
                           state, unit);
        if (!rows || CcImmuneAll(unit))
            return say(use == ControlChoice::Use::Solid && CcRowsThatTake(state.ReadyMask, state, unit) ? CcIdle::Hit
                                                                                                        : CcIdle::Immune);

        uint32 netMs = 0;
        CcPickInput input = CcInputFor(bot, state, params, unit, rows, nowMs);
        input.TeamDotOn = use == ControlChoice::Use::Solid;
        input.DispelMask = dispelledOn(index);
        input.DispelledMs = Tune::Value(botAI, Tune::Key::CcDispelled, 0u);
        input.LessCast = byTime;
        input.NetMs = &netMs;
        if (PickCc(input, state.Spells, params) == CC_NO_ROW)
        {
            input.NetMs = nullptr;
            input.DistanceYards = 0.0f;
            if (PickCc(input, state.Spells, params) != CC_NO_ROW)
                return say(CcIdle::Far);
            input.TeamDotOn = false;
            return say(PickCc(input, state.Spells, params) != CC_NO_ROW ? CcIdle::Hit : CcIdle::Short);
        }
        if (!bot->IsWithinLOSInMap(unit))
            return say(CcIdle::Sight);
        return byTime ? std::max(static_cast<float>(netMs), 1.0f) / 1000.0f : 1.0f;
    };
    ControlChoice::Choice choice;
    if (byPurpose)
    {
        ControlChoice::PurposeWeights worths;
        worths.healing = Tune::Value(botAI, Tune::Key::PpHeal, 1.0f);
        worths.defence = Tune::Value(botAI, Tune::Key::PpDefence, 1.0f);
        worths.pressure = Tune::Value(botAI, Tune::Key::PpPressure, 1.0f);
        worths.cast = Tune::Value(botAI, Tune::Key::PpCast, 1.0f);
        worths.damage = Tune::Value(botAI, Tune::Key::PpDamage, 1.0f);
        worths.wayOut = Tune::Value(botAI, Tune::Key::Try6, 0.0f);
        choice = ControlChoice::ChooseByPurpose(
            enemies, kept, window.Open(),
            [&](std::size_t index, ControlChoice::Use use, ControlChoice::Reason const& reason)
            {
                spends = reason.purpose != ControlChoice::Purpose::Damage;
                onlyInstant = reason.purpose == ControlChoice::Purpose::Cast;
                return lands(index, use) > 0.0f;
            },
            worths);
        spends = choice.purpose != ControlChoice::Purpose::Damage;
        onlyInstant = choice.purpose == ControlChoice::Purpose::Cast;
    }
    else
        choice = ControlChoice::Choose(enemies, kept, lands, weights);
    state.PickPurpose = static_cast<uint8>(choice.purpose);

    // A free healer some yards beyond the reach is worth the walk, and a control is not spent on another one meanwhile
    float const walkYards = Tune::Value(botAI, Tune::Key::CcWalk, 0.0f);
    if (walkYards > 0.0f && !PlayerbotAI::IsHeal(bot) && choice.job != ControlChoice::Job::Kill &&
        choice.job != ControlChoice::Job::Healer)
    {
        float nearest = 0.0f;
        for (std::size_t i = 0; i < enemies.size(); ++i)
        {
            ControlChoice::Use const use = ControlChoice::UseOf(enemies[i]);
            Unit* const unit = units[i];
            if (!enemies[i].healer || enemies[i].ownTarget || use == ControlChoice::Use::None || CcImmuneAll(unit))
                continue;

            CcRowMask const rows = CcRowsThatTake(CcRowsFor(state.ReadyMask & ~comboMask, use), state, unit);
            CcPickInput input = CcInputFor(bot, state, params, unit, rows, nowMs);
            input.TeamDotOn = use == ControlChoice::Use::Solid;
            float const yards = input.DistanceYards;
            float reach = 0.0f;
            // the row that reaches farthest among those that would land
            while (input.ReadyMask)
            {
                input.DistanceYards = 0.0f;
                int8 const row = PickCc(input, state.Spells, params);
                if (row == CC_NO_ROW)
                    break;
                input.ReadyMask &= ~CcOptionBit(static_cast<uint8>(row));
                reach = std::max(reach, CC_OPTIONS[row].ReachYards ? static_cast<float>(CC_OPTIONS[row].ReachYards)
                                                                   : state.Spells[row].RangeYards);
            }
            if (reach <= 0.0f || yards > reach + walkYards || (nearest > 0.0f && yards - reach >= nearest))
                continue;

            nearest = std::max(yards - reach, 0.1f);
            state.WalkTarget = unit->GetGUID();
            state.WalkReach = std::max(reach - 2.0f, 1.0f);
        }
        if (nearest > 0.0f)
            return {};
    }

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
    {
        CcNoteIdle(bot, idle);
        return {};
    }
    return CcTargetPick{units[choice.index], ControlChoice::UseOf(enemies[choice.index]), false,
                        dispelledOn(choice.index), false, savedOn(choice.index),
                        choice.purpose};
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

// Trial: an enemy that may have an interrupt ready is near enough to stop a cast of the bot
bool CcUnderInterrupt(PlayerbotAI* botAI, Player* bot)
{
    for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("fight enemies")->Get())
    {
        Unit* const unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsPlayer() || !unit->IsInMap(bot) || !unit->IsAlive())
            continue;
        uint8 const cls = unit->getClass();
        bool const ranged = cls == CLASS_HUNTER || cls == CLASS_PRIEST || cls == CLASS_SHAMAN || cls == CLASS_MAGE ||
                            cls == CLASS_WARLOCK;
        if (bot->GetDistance(unit) <= (ranged ? 30.0f : 6.0f) && !CcUnitControlled(unit) &&
            EnemyPicture::Foresee(botAI, unit, {EnemyPictureRules::Interrupt, 0}).chance >=
                EnemyPictureRules::Chance::Expected)
            return true;
    }
    return false;
}

// Trial x6 (healers), x7 (the others): no cast longer than so many ms while an enemy near may interrupt it
class ShortCastMultiplier : public Multiplier
{
public:
    ShortCastMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, "short cast") {}

    float GetValue(Action* action) override
    {
        Player* const bot = botAI->GetBot();
        uint32 const nowMs = getMSTime();
        if (!untilMs || !FocusBefore(nowMs, untilMs))
        {
            untilMs = nowMs + 200;
            float const limit =
                Tune::Value(botAI, PlayerbotAI::IsHeal(bot) ? Tune::Key::Try6 : Tune::Key::Try7, 0.0f);
            limitMs = limit > 0.0f && CcUnderInterrupt(botAI, bot) ? static_cast<uint32>(limit) : 0;
        }
        if (!limitMs || !action)
            return 1.0f;

        CastSpellAction* const cast = dynamic_cast<CastSpellAction*>(action);
        if (!cast)
            return 1.0f;
        uint32 const id = botAI->GetAiObjectContext()->GetValue<uint32>("spell id", cast->getSpell())->Get();
        SpellInfo const* const info = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
        if (!info || info->PreventionType != SPELL_PREVENTION_TYPE_SILENCE ||
            !(info->InterruptFlags & SPELL_INTERRUPT_FLAG_INTERRUPT))
            return 1.0f;
        return info->CalcCastTime(bot) > limitMs ? 0.0f : 1.0f;
    }

private:
    uint32 untilMs = 0;
    uint32 limitMs = 0;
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

    // Trial: always there, idle without a chain (its GetValue is one test)
    multipliers.push_back(new CcChainGuardMultiplier(botAI));
    multipliers.push_back(new ShortCastMultiplier(botAI));
}

void TacticCcStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    triggers.push_back(new TriggerNode("cc ready", {NextAction("team cc", TeamCcRelevance)}));
    triggers.push_back(new TriggerNode("cc far", {NextAction("reach cc target", TeamCcRelevance - 0.5f)}));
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
    if (FocusBefore(nowMs, state.ExcludedUntilMs))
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
    // Trial: no control at all, to see what controls are worth
    if (Tune::Value(botAI, Tune::Key::Try7, 0.0f) < 0.0f)
        return false;

    CcBotState& state = botAI->GetTactics().GetCcState();
    uint32 const nowMs = getMSTime();
    if (FocusBefore(nowMs, state.PickUntilMs))
        return state.PickRow != CC_NO_ROW;

    state.PickUntilMs = nowMs + CC_READY_REFRESH_MS;
    state.PickRow = CC_NO_ROW;
    state.PickIsChain = false;
    state.WalkTarget = ObjectGuid::Empty;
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
        CcNoteIdle(bot, CcIdle::Busy);
        return false;
    }

    CcRefreshTable(bot, state, nowMs);
    CcRowMask comboMask = 0;
    CcRowMask ready = CcReadyRows(bot, state, nowMs, comboMask);
    state.ReadyMask = ready;
    if (!ready)
        CcNoteIdle(bot, CcIdle::NoneReady);
    CcConfig const& config = sPlayerbotAIConfig.TacticCc;
    bool const chosen = Tune::Value(botAI, Tune::Key::CcChoice, true);
    CcParams params = state.Params;
    if (chosen)
        params.MinNetMs = Tune::Value(botAI, Tune::Key::CcNet, 0u);
    if (chosen)
        params.MinExpectedMs = Tune::Value(botAI, Tune::Key::CcWorth, CC_WORTH_MS);
    bool chains = params.Chains && config.CcChainEnable != 0;
    CcTargetPick pick;
    if (ready && !CcMoonTarget(botAI, bot, pick))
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

    chains = chains || pick.chain;
    ready &= ~pick.saved;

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
    if (chosen && !onMoon && !throughCyclone)
        ready = CcRowsThatTake(ready, state, target);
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
            CcNoteIdle(bot, CcIdle::Held);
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
        view.PartnerCastPending = CcTeamCastingCcAt(bot, target->GetGUID()) ||
                                  (pick.chain && GroupClaims::SeenControl(botAI, target).claimed);

    // A patient bot holds a ready CC for the kill window: its own target low; a chain under way is not held, nor what
    // helps to kill the own target itself
    if (!state.ReadySinceMs)
        state.ReadySinceMs = nowMs;

    bool const killWindow =
        current && current != target && current->IsAlive() && current->GetHealthPct() <= CC_KILL_WINDOW_PCT;
    bool const holdable = !view.AuraOnTarget && !pick.chain && pick.use != ControlChoice::Use::Stay;
    if ((holdable && CcHolds(params, nowMs - state.ReadySinceMs, killWindow)) || CcHealerNeeded(bot))
    {
        CcNoteIdle(bot, CcHealerNeeded(bot) ? CcIdle::Healing : CcIdle::Waits);
        return false;
    }

    CcPickInput input = CcInputFor(bot, state, params, target, ready, nowMs);
    // A chain adds control only (G4c-a review NOTE 1: a root's damage would break the team's CC and control nothing)
    input.ControlOnly = (onMoon && target == ccTarget) || view.AuraOnTarget || pick.chain;
    input.ActiveGroup = activeGroup;
    if (chosen && !onMoon)
    {
        input.DispelMask = pick.dispels;
        input.DispelledMs = Tune::Value(botAI, Tune::Key::CcDispelled, 0u);
        input.LessCast = Tune::Value(botAI, Tune::Key::CcTime, false);
    }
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
    int8 row = PickCc(input, state.Spells, params);
    if (row == CC_NO_ROW && pick.chain && view.AuraOnTarget)
    {
        // Only the kind that holds it now is left: it lands just after the end
        input.ActiveGroup = 0;
        row = PickCc(input, state.Spells, params);
        view.ImmuneUntilEnd = true;
        view.AfterMs = std::max<uint32>(view.AfterMs, CC_CHAIN_AFTER_MIN_MS);
    }
    if (row == CC_NO_ROW)
    {
        CcNoteIdle(bot, CcIdle::NoRow);
        return false;
    }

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
        CcNoteIdle(bot, CcIdle::Chain);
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

    if (!bot->IsWithinLOSInMap(target))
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

    CcNoteIdle(bot, CcIdle::Picked);
    state.PickRow = row;
    state.PickIsChain = view.AuraOnTarget;
    state.PickPurpose = static_cast<uint8>(pick.purpose);
    state.PickTarget = target->GetGUID();
    state.PickCcTarget = ccTarget->GetGUID();
    return true;
}

bool CcFarTrigger::IsActive()
{
    CcBotState const& state = botAI->GetTactics().GetCcState();
    return !state.WalkTarget.IsEmpty() && FocusBefore(getMSTime(), state.PickUntilMs + CC_READY_REFRESH_MS) &&
           !CcHealerNeeded(botAI->GetBot());
}

Unit* ReachCcTargetAction::GetTarget() { return botAI->GetUnit(botAI->GetTactics().GetCcState().WalkTarget); }

bool ReachCcTargetAction::isUseful()
{
    distance = botAI->GetTactics().GetCcState().WalkReach;
    return ReachTargetAction::isUseful();
}

bool ReachCcTargetAction::Execute(Event /*event*/)
{
    granted = false;
    refusal = Refusal::None;
    distance = botAI->GetTactics().GetCcState().WalkReach;
    Unit* const target = GetTarget();
    return target && Reach(target);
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
    // Trial x3: a druid leaves its form for the control (Execute)
    if (target && spellId && CcFormBlocks(bot, spellId))
        return true;
    if (!target || !spellId)
        return false;
    if (botAI->CanCastSpell(spellId, target, true))
    {
        CcNoteIdle(bot, CcIdle::Able);
        return true;
    }
    SpellInfo const* const refused = sSpellMgr->GetSpellInfo(spellId);
    CcNoteIdle(bot, bot->GetSpellHistory()->HasGlobalCooldown(refused) ? CcIdle::Gcd : CcIdle::Cannot);

    // What cannot be cast now must not stand in the way of the bot's other controls
    if (!botAI->GetBot()->IsNonMeleeSpellCast(false) &&
        !botAI->GetBot()->GetSpellHistory()->HasGlobalCooldown(sSpellMgr->GetSpellInfo(spellId)))
    {
        state.FailedMask |= CcOptionBit(static_cast<uint8>(state.PickRow));
        state.FailedUntilMs = getMSTime() + CC_CANNOT_MS;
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
    if (CcFormBlocks(bot, state.KnownSpell[row]) && !bot->isMoving())
        bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
    state.TeamCcCasting = true;
    bool const cast = botAI->CastSpell(state.KnownSpell[row], target);
    state.TeamCcCasting = false;
    if (!cast)
    {
        CcNoteIdle(bot, bot->isMoving() ? CcIdle::Moving : CcIdle::Failed);
        // Refused before the core saw it: the bot still walks or turns to the target. The next try goes out. Found by
        // the positioning plan (ef8c4076f, 3c91af4e9); trial x9
        if (Tune::Value(botAI, Tune::Key::Try9, 0.0f) > 0.0f && botAI->LastPrepareResult() < 0)
            return false;

        state.FailedMask |= CcOptionBit(static_cast<uint8>(row));
        state.FailedUntilMs = getMSTime() + CC_FAILED_BACKOFF_MS;
        return false;
    }

    CcNoteIdle(bot, CcIdle::Cast);
    MatchTrace::OnPurpose(bot, state.PickPurpose, target->GetGUID(), state.KnownSpell[row]);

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
