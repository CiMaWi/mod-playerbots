/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "CcTargetValue.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>

#include "AiObjectContext.h"
#include "Awareness.h"
#include "CombatTarget.h"
#include "CombatTrace.h"
#include "ControlRules.h"
#include "ControlStrategy.h"
#include "FightListValue.h"
#include "GameTime.h"
#include "Group.h"
#include "GroupClaimsBot.h"
#include "ItemUsable.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "ReachRule.h"
#include "RtiTargetValue.h"
#include "ServerFacade.h"
#include "SharedDefines.h"
#include "SnareTargetValue.h"
#include "Spell.h"
#include "SpellAuraDefines.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "TestConstraints.h"
#include "ThreatValues.h"
#include "WorldLog.h"

namespace
{
using ControlRules::DrStep;
using ControlRules::Word;

// At most this many units due in one pick (the bot's attackers that pass every test)
constexpr std::size_t DUE_MAX = 24;
// The step this cast would get in the tool's diminishing-returns group (CF.140 (5)); no group: full
DrStep ReadDr(Unit* unit, DiminishingGroup group)
{
    if (group == DIMINISHING_NONE)
        return DrStep::Full;
    switch (unit->GetDiminishing(group))
    {
        case DIMINISHING_LEVEL_1:
            return DrStep::Full;
        case DIMINISHING_LEVEL_2:
            return DrStep::Half;
        case DIMINISHING_LEVEL_3:
            return DrStep::Quarter;
        default:
            return DrStep::Immune;
    }
}

// A periodic damage aura on the unit, whoever cast it (CF.140 (7))
bool TakesDot(Unit* unit)
{
    return unit->HasAuraType(SPELL_AURA_PERIODIC_DAMAGE) || unit->HasAuraType(SPELL_AURA_PERIODIC_DAMAGE_PERCENT) ||
           unit->HasAuraType(SPELL_AURA_PERIODIC_LEECH);
}

// The cast test at the unit and its refusal for the trace; the engine's own reading is left as it was
bool CastTest(PlayerbotAI* botAI, uint32 spellId, Unit* unit, CombatTally::CastRefusal& refusal)
{
    CombatTally::CastRefusal const saved = botAI->castRefusal;
    botAI->castRefusal = CombatTally::CastRefusal::None;
    bool const castOk = botAI->CanCastSpell(spellId, unit);
    refusal = botAI->castRefusal;
    botAI->castRefusal = saved;
    return castOk;
}

// KC32: the unit stands within the tool's range as the core's cast tests it (Spell::CheckRange, strict); a tool
// cast at the bot itself (a cone or a circle round it) reaches as far as its widest effect, as the core's area
// search measures it. The minimum range is the cast test's
bool InToolRange(Player* bot, SpellInfo const* tool, Unit* unit)
{
    float const range = tool->GetMaxRange(false, bot);
    if (range <= 0.0f)
    {
        float radius = 0.0f;
        for (SpellEffectInfo const& effect : tool->Effects)
            if (effect.IsEffect() && effect.HasRadius())
                radius = std::max(radius, effect.CalcRadius(bot));
        if (radius <= 0.0f)
            return true;
        radius += bot->GetLeewayBonusRadius() + (unit->IsControlledByPlayer() ? 0.0f : unit->GetCombatReach());
        return bot->GetExactDist(unit) <= radius;
    }
    if (tool->RangeEntry->Flags != SPELL_RANGE_MELEE)
        return bot->IsWithinCombatRange(unit, range);
    float const bonus = bot->GetLeewayBonusRange(unit) > 0.0f ? MIN_MELEE_REACH : 2.0f * MIN_MELEE_REACH;
    return bot->IsWithinMeleeRange(unit, std::max(range - bonus, 0.0f));
}
}  // namespace

Unit* UpdatePickValue::Get()
{
    uint32 const now = static_cast<uint32>(GameTime::GetGameTimeMS().count());
    Unit* const target = context->GetValue<Unit*>("current target")->Get();
    ObjectGuid const targetNow = target ? target->GetGUID() : ObjectGuid::Empty;
    if (picked && stampMs == now && targetGuid == targetNow)
        return value = pickGuid.IsEmpty() ? nullptr : botAI->GetUnit(pickGuid);

    Unit* const pick = TargetValue::Get();
    picked = true;
    stampMs = now;
    targetGuid = targetNow;
    pickGuid = pick ? pick->GetGUID() : ObjectGuid::Empty;
    return pick;
}

// The crowd-control hold (CF14b, CF.139 to CF.142): every attacker is judged by ControlRules::HoldDue in its fixed
// order, the inputs read only as far as the order reaches; a unit passed over leaves its word in combat_hold (traced
// bots), the units due go to ControlRules::Pick. A cast refused for its cooldown ends the pick with no row (CF.149)
class FindTargetForCcStrategy : public FindTargetStrategy
{
public:
    FindTargetForCcStrategy(PlayerbotAI* botAI, std::string const& spell) : FindTargetStrategy(botAI), spell(spell) {}

    // The tool and the fight, read once a pick; false: the bot knows no such spell (no pick, nothing written)
    bool Begin()
    {
        bot = botAI->GetBot();
        AiObjectContext* context = botAI->GetAiObjectContext();
        spellId = context->GetValue<uint32>("spell id", spell)->Get();
        tool = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
        if (!bot || !tool)
            return false;

        creaturesOnly = (CcOldActionName(spell, true) || CcOldActionName(spell, false)) && CcTacticActs(botAI);
        grouped = bot->GetGroup() != nullptr;
        mark = context->GetValue<Unit*>("rti cc target")->Get();
        target = context->GetValue<Unit*>("current target")->Get();
        ItemUse::FightDanger const& fight = ItemUse::GetFightDanger(botAI);
        // expected too: a fighter just come counts before he has taken any health (awareness-5 AX7a)
        danger = std::max({fight.danger, fight.groupDanger, fight.expected});
        castMs = tool->CalcCastTime(bot);
        drGroup = GetDiminishingReturnsGroupForSpell(tool, false);
        toolBreaks = GroupClaims::BreaksByDamage(tool);
        trapReach = GroupClaims::TrapSpellOf(tool).reach;
        if (std::uint64_t const guid = Awareness::PromisedHold(botAI, spellId))
            promised = botAI->GetUnit(ObjectGuid(guid));
        return true;
    }

    // The fighters, and the promised creature also when it does not fight yet
    GuidVector Units() const
    {
        GuidVector units = FightListValue::Fighters(botAI);
        if (promised && std::find(units.begin(), units.end(), promised->GetGUID()) == units.end())
            units.push_back(promised->GetGUID());
        return units;
    }

    void CheckAttacker(Unit* unit, ThreatManager* /*threatMgr*/) override
    {
        if (ended || (creaturesOnly && unit->GetCharmerOrOwnerPlayerOrPlayerItself()))
            return;
        ++judged;
        // Read apart from the judging, which may refuse the unit before it comes to the own control
        if (Aura const* const held = botAI->GetAura(spell, unit, true))
            ownRunsOut = ownRunsOut || !ControlRules::OwnControlBlocks(held->GetDuration(), held->GetMaxDuration(),
                                                                       castMs, unit->IsControlledByPlayer());
        Word const word = Judge(unit);
        bool const endsPick = ControlRules::EndsPick(word, refusal == CombatTally::CastRefusal::Cooldown);
        if (unit == mark)
        {
            markJudged = true;
            markWord = word;
            markEnded = endsPick;
        }
        if (endsPick)
        {
            ended = true;
            return;
        }
        if (word == Word::None)
        {
            if (count < DUE_MAX)
            {
                due[count] = DueOf(unit);
                units[count++] = unit;
            }
            return;
        }
        if (word == Word::Danger)
        {
            underBar = true;
            return;
        }
        if (word != Word::Target)
            CombatTrace::Hold(botAI, ControlRules::WordName(word), spell, spellId, unit, danger,
                              word == Word::Cast ? refusal : CombatTally::CastRefusal::None);
    }

    // Under the danger bar one row with no unit; then the pick among the units due
    Unit* Finish()
    {
        if (underBar)
            CombatTrace::Hold(botAI, ControlRules::WordName(Word::Danger), spell, spellId, nullptr, danger,
                              CombatTally::CastRefusal::None);
        Unit* answer = nullptr;
        if (!ended)
        {
            std::size_t const best =
                ControlRules::Pick(std::span<ControlRules::Due const>(due.data(), count), grouped, ownRunsOut);
            answer = best == ControlRules::NO_PICK ? nullptr : units[best];
        }
        TracePick(answer);
        return answer;
    }

private:
    // CF14d6's trace line (casttrace, grouped bots; once per pick, so once per update): combat_hold `pick`, reason the
    // tool, value the danger, ref the attackers judged; mark: the mark's guid counter, minus the icon's counter when
    // the group has the icon but `rti cc target` refused it, 0 for none; word: the mark's word (ControlRules::Word),
    // +100 when the pick ended on it (a cooldown refusal), -1 not judged (not among the attackers), -2 the pick ended
    // before it; answer: the pick's guid counter, 0 for none
    void TracePick(Unit* answer)
    {
        if (!grouped || !TestConstraints::CombatTraced(botAI->testConstraints) || !WorldLog::Active())
            return;

        float markId = mark ? static_cast<float>(mark->GetGUID().GetCounter()) : 0.0f;
        if (!mark)
        {
            std::string const rti = botAI->GetAiObjectContext()->GetValue<std::string>("rti cc")->Get();
            int32 const index = RtiTargetValue::GetRtiIndex(rti);
            if (index != -1)
                if (ObjectGuid const icon = bot->GetGroup()->GetTargetIcon(index))
                    markId = -static_cast<float>(icon.GetCounter());
        }
        float const word = markJudged ? static_cast<float>(markWord) + (markEnded ? 100.0f : 0.0f)
                           : ended    ? -2.0f
                                      : -1.0f;
        WorldLogFormat::Alternatives alternatives{
            {"mark", markId},
            {"word", word},
            {"answer", answer ? static_cast<float>(answer->GetGUID().GetCounter()) : 0.0f}};
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::CombatHold, "pick", spell, danger, alternatives, judged);
    }

    // The master's mark, or the creature the bot promised to hold first (awareness-5 AX7d1)
    bool Ordered(Unit const* unit) const { return unit == mark || unit == promised; }

    // HoldDue after each group of inputs: a field not read yet passes, so the answer is the first failing test read
    Word Judge(Unit* unit)
    {
        ControlRules::HoldInput in;
        in.marked = Ordered(unit);
        in.isTarget = unit == target;
        in.danger = danger;
        in.healthBar = sPlayerbotAIConfig.MediumHealth;
        Word word = ControlRules::HoldDue(in);
        if (word != Word::None)
            return word;

        in.lands = GroupClaims::ControlLands(tool, unit, bot);
        if (!in.lands)
            return ControlRules::HoldDue(in);

        in.occupied = trapReach > 0.0f && Occupied(unit);
        if (in.occupied)
            return ControlRules::HoldDue(in);

        in.castOk = CastTest(botAI, spellId, unit, refusal);
        if (!in.castOk)
            return ControlRules::HoldDue(in);

        // The cast test passes a unit that looks away; the core refuses Gouge at it
        bool const needsFace = tool->HasAttribute(SPELL_ATTR0_CU_REQ_TARGET_FACING_CASTER);
        in.castOk = !needsFace || unit->HasInArc(static_cast<float>(M_PI), bot);
        if (!in.castOk)
            return ControlRules::HoldDue(in);

        // Nobody walks to the unit for a hold
        in.inRange = trapReach > 0.0f || InToolRange(bot, tool, unit);
        if (!in.inRange)
        {
            refusal = CombatTally::CastRefusal::Range;
            return ControlRules::HoldDue(in);
        }

        if (!in.marked)
        {
            in.healthPct = unit->GetHealthPct();
            in.heldByTank = HeldByTank(unit);
            in.inPack = InPack(unit);
            word = ControlRules::HoldDue(in);
            if (word != Word::None)
                return word;
        }

        CombatTarget::ControlOn const on = CombatTarget::ReadControl(unit);
        Aura const* const held = botAI->GetAura(spell, unit, true);
        own = held != nullptr;
        // The own aura follows the renewal rule; only a longer control of another is read as a control to land after
        bool const another = !held || on.leftMs < 0 || on.leftMs > held->GetDuration();
        in.controlled = (held && ControlRules::OwnControlBlocks(held->GetDuration(), held->GetMaxDuration(), castMs,
                                                                unit->IsControlledByPlayer())) ||
                        (another && ControlRules::ControlBlocks(on.present, on.leftMs, castMs));
        in.dr = ReadDr(unit, drGroup);
        in.claimed = grouped && GroupClaims::SeenControl(botAI, unit).claimed;
        in.toolBreaks = toolBreaks;
        in.dot = toolBreaks && (TakesDot(unit) || (trapReach > 0.0f && catchDot));
        return ControlRules::HoldDue(in);
    }

    // A trap tool (CF.169 (2)): another enemy within the trap's reach of the bot, where it lies. In the same pass, once
    // a pick, the trap's catch (CF.175): an enemy whose victim is the bot comes to the trap, so its damage over time
    // is the trap's `dot` too
    bool Occupied(Unit* unit)
    {
        if (!trapRead)
        {
            trapRead = true;
            for (ObjectGuid const guid : FightListValue::Fighters(botAI))
            {
                Unit* const other = botAI->GetUnit(guid);
                if (!other || !other->IsAlive())
                    continue;
                if (bot->IsWithinDist(other, trapReach))
                    ++withinReach;
                catchDot = catchDot || (other->GetVictim() == bot && TakesDot(other));
            }
        }
        return ControlRules::Occupied(withinReach, bot->IsWithinDist(unit, trapReach));
    }

    // The unit's victim is a player of the bot's group, not the bot, who is a tank (CF.139 (3))
    bool HeldByTank(Unit* unit) const
    {
        Unit* const victim = unit->GetVictim();
        Player* const player = victim ? victim->ToPlayer() : nullptr;
        return ControlRules::HeldByTank(grouped, player && bot->IsInSameRaidWith(player), victim == bot,
                                        player && PlayerbotAI::IsTank(player));
    }

    // The old `aoe count` skip, the values read once a pick
    bool InPack(Unit* unit)
    {
        if (!aoeRead)
        {
            aoeRead = true;
            AiObjectContext* context = botAI->GetAiObjectContext();
            aoeCount = context->GetValue<uint8>("aoe count")->Get();
            if (aoeCount > 2)
                aoe = context->GetValue<WorldLocation>("aoe position")->Get();
        }
        float const distance =
            aoeCount > 2 ? ServerFacade::instance().GetDistance2d(unit, aoe.GetPositionX(), aoe.GetPositionY()) : 0.0f;
        return ControlRules::InPackMiddle(aoeCount, distance, sPlayerbotAIConfig.AoeRadius);
    }

    // The pick's order (CF.139 (5)): lacking a tank or a damage dealer among its attackers, else the distance from the
    // group's nearest tank; only a grouped bot reads them
    ControlRules::Due DueOf(Unit* unit)
    {
        ControlRules::Due d;
        d.marked = Ordered(unit);
        d.own = own;
        if (!grouped || d.marked)
            return d;

        uint32 tankCount = 0;
        uint32 dpsCount = 0;
        GetPlayerCount(unit, &tankCount, &dpsCount);
        d.lacksRole = !tankCount || !dpsCount;
        if (d.lacksRole)
            return d;

        float minDistance = botAI->GetRange("spell");
        for (Player* member : ReachRule::MembersInReach(bot))
        {
            if (!member->IsAlive() || member == bot || !PlayerbotAI::IsTank(member))
                continue;
            minDistance = std::min(minDistance, ServerFacade::instance().GetDistance2d(member, unit));
        }
        d.tankDistance = minDistance;
        return d;
    }

    std::string const& spell;
    Player* bot = nullptr;
    uint32 spellId = 0;
    SpellInfo const* tool = nullptr;
    bool creaturesOnly = false;  // the Cc tactic acts and this tool is its own at players and their pets
    bool grouped = false;
    bool ended = false;
    bool ownRunsOut = false;  // the own control on a unit is due for its renewal
    Unit* mark = nullptr;
    Unit* promised = nullptr;
    Unit* target = nullptr;
    float danger = 0.0f;
    uint32 castMs = 0;
    DiminishingGroup drGroup = DIMINISHING_NONE;
    bool toolBreaks = false;
    float trapReach = 0.0f;  // a trap tool's reach (GroupClaims::TrapSpellOf), 0 for another tool
    bool trapRead = false;
    std::uint32_t withinReach = 0;
    bool catchDot = false;  // an enemy whose victim is the bot carries a periodic damage aura (CF.175)
    CombatTally::CastRefusal refusal = CombatTally::CastRefusal::None;
    bool aoeRead = false;
    uint8 aoeCount = 0;
    WorldLocation aoe;
    bool underBar = false;
    bool own = false;  // the unit Judge last passed carries the bot's own aura of the tool
    uint32 judged = 0;
    bool markJudged = false;
    Word markWord = Word::None;
    bool markEnded = false;
    std::array<ControlRules::Due, DUE_MAX> due{};
    std::array<Unit*, DUE_MAX> units{};
    std::size_t count = 0;
};

Unit* HoldTargetValue::Calculate() { return Awareness::HoldToCome(botAI).unit; }

Unit* CcTargetValue::Calculate()
{
    FindTargetForCcStrategy strategy(botAI, qualifier);
    if (!strategy.Begin())
        return nullptr;
    FindTargetAmong(strategy.Units(), &strategy);
    return strategy.Finish();
}

// Relieve (CF14d, CF.151, CF.152): every attacker whose victim is a candidate is judged by ControlRules::ReliefDue in
// its order, the inputs read only as far as the order reaches (the tool's range beside the cast test, which passes a
// unit out of it, KC32); a candidate passed over leaves its word in combat_relieve (traced bots), the units due go to
// ControlRules::ReliefPick. A cast refused for its cooldown ends the pick with no row (CF.149). A tool kept for casts
// (CF.318) relieves nobody while an attacker in its reach can cast
class FindTargetForRelieveStrategy : public FindTargetStrategy
{
public:
    FindTargetForRelieveStrategy(PlayerbotAI* botAI, std::string const& spell, bool keepForCasts)
        : FindTargetStrategy(botAI), spell(spell), keepForCasts(keepForCasts)
    {
    }

    // The tool, read once a pick; false: the bot knows no such spell or the tool relieves nothing (no pick, nothing
    // written)
    bool Begin()
    {
        bot = botAI->GetBot();
        AiObjectContext* context = botAI->GetAiObjectContext();
        spellId = context->GetValue<uint32>("spell id", spell)->Get();
        tool = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
        if (!bot || !tool)
            return false;

        GroupClaims::ReliefEffects const relief = GroupClaims::ReliefOf(tool);
        kind = ControlRules::ReliefKindOf(relief.stuns, relief.roots, relief.slows, GroupClaims::BreaksByDamage(tool));
        if (kind == ControlRules::ReliefKind::None)
            return false;

        grouped = bot->GetGroup() != nullptr;
        target = context->GetValue<Unit*>("current target")->Get();
        castMs = tool->CalcCastTime(bot);
        drGroup = GetDiminishingReturnsGroupForSpell(tool, false);
        if (keepForCasts)
            reach = std::max(tool->GetMaxRange(false, bot), NOMINAL_MELEE_RANGE);
        return true;
    }

    // The tool is a stun (read by Begin)
    bool Stuns() const { return kind == ControlRules::ReliefKind::Stun; }

    // the open world fights whom its hostile acts show: a caster need not swing at anyone
    Player* VictimOf(Unit* unit) const
    {
        Unit* const victim = unit->IsPlayer() && !bot->GetMap()->Instanceable()
                                 ? botAI->GetUnit(ObjectGuid(Awareness::FightsWhom(bot, unit)))
                                 : unit->GetVictim();
        Player* const player = victim ? victim->ToPlayer() : nullptr;
        if (!player)
            return nullptr;
        bool const ours =
            player == bot || (grouped && player->GetMap() == bot->GetMap() && bot->IsInSameRaidWith(player));
        return ours ? player : nullptr;
    }

    void CheckAttacker(Unit* unit, ThreatManager* /*threatMgr*/) override
    {
        if (ended)
            return;
        Player* const victim = VictimOf(unit);
        Word const word = Judge(unit, victim);
        if (ControlRules::EndsPick(word, refusal == CombatTally::CastRefusal::Cooldown))
        {
            ended = true;
            return;
        }
        if (word == Word::None)
        {
            if (count < DUE_MAX)
            {
                due[count] = ControlRules::ReliefCandidate{victim && PlayerbotAI::IsHeal(victim), unit == target};
                units[count++] = unit;
            }
            return;
        }
        if (word != Word::Target)
            CombatTrace::Hold(botAI, ControlRules::WordName(word), spell, spellId, unit, 0.0f,
                              word == Word::Cast ? refusal : CombatTally::CastRefusal::None,
                              CombatTrace::PassRow::Relieve);
    }

    Unit* Finish()
    {
        if (ended)
            return nullptr;
        std::size_t const best =
            ControlRules::ReliefPick(std::span<ControlRules::ReliefCandidate const>(due.data(), count));
        return best == ControlRules::NO_PICK ? nullptr : units[best];
    }

private:
    // The attacker's victim when it is the bot or a player of its group on its map (CF.151 (1)), else none. A player in
    // ReliefDue after each group of inputs: a field not read yet passes, so the answer is the first failing test read
    Word Judge(Unit* unit, Player* victim)
    {
        ControlRules::ReliefInput in;
        in.kind = kind;
        in.victimOk = ControlRules::ReliefVictim(victim != nullptr, victim && PlayerbotAI::IsTank(victim));
        in.spared = victim && ControlRules::SparesHealthy(spell, victim == bot, bot->GetLevel()) &&
                    victim->GetHealthPct() >= static_cast<float>(sPlayerbotAIConfig.MediumHealth);
        in.onItsWay = true;
        // A creature that runs has no victim; a player in fear is judged by whom it fights, as before
        in.runs = !unit->IsPlayer() && RunsByItself(unit);
        Word word = ControlRules::ReliefDue(in);
        if (word != Word::None)
            return word;

        in.lands = GroupClaims::ReliefLands(tool, unit, bot);
        if (!in.lands)
            return ControlRules::ReliefDue(in);

        in.castOk = CastTest(botAI, spellId, unit, refusal);
        if (!in.castOk)
            return ControlRules::ReliefDue(in);

        in.inRange = InToolRange(bot, tool, unit);
        if (!in.inRange)
        {
            refusal = CombatTally::CastRefusal::Range;
            return ControlRules::ReliefDue(in);
        }

        bool const snare = kind == ControlRules::ReliefKind::Snare;
        if (snare && victim && !in.runs)
        {
            in.onItsWay = ControlRules::OnItsWay(unit->isMoving(), unit->IsWithinMeleeRange(victim));
            if (!in.onItsWay)
                return ControlRules::ReliefDue(in);
        }

        CombatTarget::ControlOn const on = CombatTarget::ReadControl(unit);
        in.controlled = ControlRules::ControlBlocks(on.present, on.leftMs, castMs);
        in.anySnare =
            snare && (unit->HasAuraType(SPELL_AURA_MOD_ROOT) || unit->HasAuraType(SPELL_AURA_MOD_DECREASE_SPEED));
        word = ControlRules::ReliefDue(in);
        if (word != Word::None)
            return word;

        in.dr = ReadDr(unit, drGroup);
        in.claimed = grouped && GroupClaims::SeenControl(botAI, unit).claimed;
        word = ControlRules::ReliefDue(in);
        if (word != Word::None || !keepForCasts)
            return word;
        in.kept = ControlRules::KeptForCasts(true, CasterInReach());
        return ControlRules::ReliefDue(in);
    }

    // An attacker alive, in the tool's reach as the interrupt pick reads it, with mana (CF.318); read once a pick
    bool CasterInReach()
    {
        if (casterRead)
            return caster;
        casterRead = true;
        for (ObjectGuid const guid : FightListValue::Fighters(botAI))
        {
            Unit* const unit = botAI->GetUnit(guid);
            if (unit && unit->IsAlive() && bot->IsWithinCombatRange(unit, reach) && unit->GetPower(POWER_MANA) > 0)
            {
                caster = true;
                break;
            }
        }
        return caster;
    }

    std::string const& spell;
    bool const keepForCasts;
    float reach = 0.0f;
    bool casterRead = false;
    bool caster = false;
    Player* bot = nullptr;
    uint32 spellId = 0;
    SpellInfo const* tool = nullptr;
    ControlRules::ReliefKind kind = ControlRules::ReliefKind::None;
    bool grouped = false;
    bool ended = false;
    Unit* target = nullptr;
    uint32 castMs = 0;
    DiminishingGroup drGroup = DIMINISHING_NONE;
    CombatTally::CastRefusal refusal = CombatTally::CastRefusal::None;
    std::array<ControlRules::ReliefCandidate, DUE_MAX> due{};
    std::array<Unit*, DUE_MAX> units{};
    std::size_t count = 0;
};

Unit* RelieveTargetValue::Calculate()
{
    // CF.151 (5): in a flight the flight's aim, nothing judged
    stunsAtBot = false;
    if (Awareness::Fleeing(botAI))
        return SnareTargetValue::FlightAim(botAI);

    FindTargetForRelieveStrategy strategy(botAI, qualifier, keepForCasts);
    if (!strategy.Begin())
        return nullptr;
    FindTargetAmong(FightListValue::Fighters(botAI), &strategy);
    Unit* const picked = strategy.Finish();
    stunsAtBot = picked && strategy.Stuns() && strategy.VictimOf(picked) == botAI->GetBot();
    return picked;
}

bool UsesTimeValue::Get()
{
    uint32 const now = static_cast<uint32>(GameTime::GetGameTimeMS().count());
    if (read && stampMs == now)
        return value;
    read = true;
    stampMs = now;
    return CalculatedValue<bool>::Get();
}

static_assert(ControlRules::HealsOutOfCombat(CLASS_PALADIN) && ControlRules::HealsOutOfCombat(CLASS_PRIEST) &&
                  ControlRules::HealsOutOfCombat(CLASS_SHAMAN) && ControlRules::HealsOutOfCombat(CLASS_DRUID),
              "OUT_OF_COMBAT_HEALERS holds the core's class ids");

bool UsesTimeValue::Calculate()
{
    // A heal due in the time (CF.187): the patient below AlmostFull, and the bot or a living member of its group on
    // its map heals out of combat
    if (!patientHealth)
        patientHealth = context->GetValue<uint8>("health", "party member to heal");
    float const patientPct = static_cast<float>(patientHealth->Get());
    float const almostFull = static_cast<float>(sPlayerbotAIConfig.AlmostFullHealth);
    bool healerNear = false;
    if (patientPct < almostFull)
    {
        std::array<uint8, MAXRAIDSIZE> members{};
        std::size_t count = 0;
        if (!ControlRules::HealsOutOfCombat(bot->getClass()))
            if (Group* const group = bot->GetGroup())
                for (GroupReference* ref = group->GetFirstMember(); ref && count < members.size(); ref = ref->next())
                {
                    Player* const member = ref->GetSource();
                    if (member && member != bot && ReachRule::InReach(bot, member) && member->IsAlive())
                        members[count++] = member->getClass();
                }
        healerNear = ControlRules::HealerNear(bot->getClass(), std::span<uint8 const>(members.data(), count));
    }

    // A bandage: item use's own need, offer and ChannelHeld
    ItemUse::UsableEntry const* const offered = ItemUse::OfferedEntry(botAI, ItemUse::FightOffer(botAI));
    bool const bandage = offered && offered->channeled && offered->kind == ItemUse::Kind::Heal;

    return ControlRules::UsesTime(patientPct, almostFull, healerNear, bandage);
}
