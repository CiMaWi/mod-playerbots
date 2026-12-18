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
#include "CombatTrace.h"
#include "ControlRules.h"
#include "Group.h"
#include "GroupClaimsBot.h"
#include "ItemUsable.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "ServerFacade.h"
#include "SharedDefines.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"

namespace
{
using ControlRules::DrStep;
using ControlRules::Word;

// At most this many units due in one pick (the bot's attackers that pass every test)
constexpr std::size_t DUE_MAX = 24;
constexpr uint64 BANISH_MASK = uint64(1) << MECHANIC_BANISH;

// The longest control on the unit the hold reads (CF.140 (4)): the stun, fear, confuse and charm auras and a banish;
// leftMs -1 for one without an end
struct ControlOn
{
    bool present = false;
    int32 leftMs = 0;

    void Add(Aura const* aura)
    {
        if (!aura)
            return;
        int32 const left = aura->GetDuration();
        if (!present)
        {
            present = true;
            leftMs = left;
        }
        else if (leftMs >= 0 && (left < 0 || left > leftMs))
            leftMs = left;
    }
};

ControlOn ReadControl(Unit* unit)
{
    ControlOn on;
    for (AuraType const type : {SPELL_AURA_MOD_STUN, SPELL_AURA_MOD_FEAR, SPELL_AURA_MOD_CONFUSE, SPELL_AURA_MOD_CHARM})
        for (AuraEffect const* effect : unit->GetAuraEffectsByType(type))
            on.Add(effect->GetBase());
    for (auto const& [spellId, application] : unit->GetAppliedAuras())
    {
        Aura const* aura = application->GetBase();
        SpellInfo const* info = aura->GetSpellInfo();
        if (info->Mechanic == MECHANIC_BANISH || (info->GetAllEffectsMechanicMask() & BANISH_MASK))
            on.Add(aura);
    }
    return on;
}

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
}  // namespace

// The crowd-control hold (CF14b, CF.139 to CF.142): every attacker is judged by ControlRules::HoldDue in its fixed
// order, the inputs read only as far as the order reaches; a unit passed over leaves its word in combat_hold (traced
// bots), the units due go to ControlRules::Pick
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

        grouped = bot->GetGroup() != nullptr;
        mark = context->GetValue<Unit*>("rti cc target")->Get();
        target = context->GetValue<Unit*>("current target")->Get();
        ItemUse::FightDanger const& fight = ItemUse::GetFightDanger(botAI);
        danger = std::max(fight.danger, fight.groupDanger);
        castMs = tool->CalcCastTime(bot);
        drGroup = GetDiminishingReturnsGroupForSpell(tool, false);
        toolBreaks = GroupClaims::BreaksByDamage(tool);
        return true;
    }

    void CheckAttacker(Unit* unit, ThreatManager* /*threatMgr*/) override
    {
        Word const word = Judge(unit);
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
        std::size_t const best = ControlRules::Pick(std::span<ControlRules::Due const>(due.data(), count), grouped);
        return best == ControlRules::NO_PICK ? nullptr : units[best];
    }

private:
    // HoldDue after each group of inputs: a field not read yet passes, so the answer is the first failing test read
    Word Judge(Unit* unit)
    {
        ControlRules::HoldInput in;
        in.marked = unit == mark;
        in.isTarget = unit == target;
        in.danger = danger;
        Word word = ControlRules::HoldDue(in);
        if (word != Word::None)
            return word;

        in.lands = GroupClaims::ControlLands(tool, unit, bot);
        if (!in.lands)
            return ControlRules::HoldDue(in);

        // the cast test's refusal for the trace; the engine's own reading is left as it was
        CombatTally::CastRefusal const saved = botAI->castRefusal;
        botAI->castRefusal = CombatTally::CastRefusal::None;
        in.castOk = botAI->CanCastSpell(spellId, unit);
        refusal = botAI->castRefusal;
        botAI->castRefusal = saved;
        if (!in.castOk)
            return ControlRules::HoldDue(in);

        if (!in.marked)
        {
            in.healthPct = unit->GetHealthPct();
            in.heldByTank = HeldByTank(unit);
            in.inPack = InPack(unit);
            word = ControlRules::HoldDue(in);
            if (word != Word::None)
                return word;
        }

        ControlOn const on = ReadControl(unit);
        in.controlled = ControlRules::ControlBlocks(on.present, on.leftMs, castMs);
        in.dr = ReadDr(unit, drGroup);
        in.claimed = grouped && GroupClaims::SeenControl(botAI, unit).claimed;
        in.toolBreaks = toolBreaks;
        in.dot = toolBreaks && TakesDot(unit);
        return ControlRules::HoldDue(in);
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
        d.marked = unit == mark;
        if (!grouped || d.marked)
            return d;

        uint32 tankCount = 0;
        uint32 dpsCount = 0;
        GetPlayerCount(unit, &tankCount, &dpsCount);
        d.lacksRole = !tankCount || !dpsCount;
        if (d.lacksRole)
            return d;

        float minDistance = botAI->GetRange("spell");
        Group::MemberSlotList const& groupSlot = bot->GetGroup()->GetMemberSlots();
        for (Group::member_citerator itr = groupSlot.begin(); itr != groupSlot.end(); itr++)
        {
            Player* member = ObjectAccessor::FindPlayer(itr->guid);
            if (!member || !member->IsAlive() || member == bot || !PlayerbotAI::IsTank(member))
                continue;
            minDistance = std::min(minDistance, ServerFacade::instance().GetDistance2d(member, unit));
        }
        d.tankDistance = minDistance;
        return d;
    }

    std::string const spell;
    Player* bot = nullptr;
    uint32 spellId = 0;
    SpellInfo const* tool = nullptr;
    bool grouped = false;
    Unit* mark = nullptr;
    Unit* target = nullptr;
    float danger = 0.0f;
    uint32 castMs = 0;
    DiminishingGroup drGroup = DIMINISHING_NONE;
    bool toolBreaks = false;
    CombatTally::CastRefusal refusal = CombatTally::CastRefusal::None;
    bool aoeRead = false;
    uint8 aoeCount = 0;
    WorldLocation aoe;
    bool underBar = false;
    std::array<ControlRules::Due, DUE_MAX> due{};
    std::array<Unit*, DUE_MAX> units{};
    std::size_t count = 0;
};

Unit* CcTargetValue::Calculate()
{
    FindTargetForCcStrategy strategy(botAI, qualifier);
    if (!strategy.Begin())
        return nullptr;
    FindTarget(&strategy);
    return strategy.Finish();
}
