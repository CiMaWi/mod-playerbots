/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "DKActions.h"

#include <algorithm>

#include "GenericSpellActions.h"
#include "HysteriaRules.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "SpecTableStrategy.h"

namespace HysteriaRules = deathknight::HysteriaRules;

namespace
{
constexpr uint32 SPELL_HYSTERIA = 49016;
// the action answers with the unit it cast on for this long; the spell's own cooldown is minutes
constexpr uint32 HYSTERIA_NAMED_MS = 100;
// the reach spell_dk_death_pact asks for
constexpr float DEATH_PACT_YARDS = 100.0f;

// Strangulate as an interrupt (G5c): the target is out of mind freeze's melee range, or mind freeze cannot be cast now
bool StrangulateIsWorthIt(PlayerbotAI* botAI, Unit* target)
{
    Player* const bot = botAI->GetBot();
    return target && (!bot->IsWithinMeleeRange(target) || !botAI->CanCastSpell("mind freeze", target));
}
}  // namespace

bool CastStrangulateAction::isUseful()
{
    return StrangulateIsWorthIt(botAI, GetTarget()) && CastSpellAction::isUseful();
}

bool CastStrangulateOnEnemyHealerAction::isUseful()
{
    return StrangulateIsWorthIt(botAI, GetTarget()) && CastSpellOnEnemyHealerAction::isUseful();
}

// Unbreakable Armor taps a blood rune first (the old Frost list's prerequisite, INTERFACE 15.22)
std::vector<NextAction> CastUnbreakableArmorAction::getPrerequisites()
{
    return NextAction::merge({NextAction("blood tap")}, CastBuffSpellAction::getPrerequisites());
}

// One ghoul at a time: the spell's own checks do not ask for the one that is out, and a second cast raises nothing
bool CastRaiseDeadAction::isUseful()
{
    return !bot->GetPet() && !bot->GetGuardianPet() && CastBuffSpellAction::isUseful();
}

// The core starts this spell's cooldown on an event, and its script then takes the hold off again: without a cooldown
// of our own a row would press it on every tick
bool CastRaiseDeadAction::Execute(Event event)
{
    const bool result = CastBuffSpellAction::Execute(event);

    if (!result)
        return false;

    const uint32_t spellId = AI_VALUE2(uint32_t, "spell id", spell);

    bot->GetSpellHistory()->AddCooldown(spellId, 0, Milliseconds(3 * MINUTE * IN_MILLISECONDS));

    return true;
}

// The spell's own script refuses it without a living undead of the bot's own in reach (spell_dk_death_pact). The cast
// gate's test cast loads no script, so the row would fail on every tick at critical health
bool CastDeathPactAction::isUseful()
{
    if (!CastBuffSpellAction::isUseful())
        return false;
    return std::any_of(bot->m_Controlled.begin(), bot->m_Controlled.end(),
                       [this](Unit* unit)
                       {
                           return unit->IsCreature() && unit->IsAlive() && unit->GetOwnerGUID() == bot->GetGUID() &&
                                  unit->GetCreatureType() == CREATURE_TYPE_UNDEAD &&
                                  unit->IsWithinDist(bot, DEATH_PACT_YARDS, false);
                       });
}

char const* CastPresenceAtRestAction::PresenceOf(PlayerbotAI* botAI)
{
    SpecTableStrategy* const table = SpecTableStrategy::Of(botAI);
    if (!table)
        return nullptr;
    bool const tank = table->Table().role == spec::Role::Tank;
    return tank && botAI->GetAiObjectContext()->GetValue<uint32>("spell id", "frost presence")->Get()
               ? "frost presence"
               : "blood presence";
}

bool CastPresenceAtRestAction::isUseful()
{
    char const* const presence = PresenceOf(botAI);
    if (!presence)
        return false;
    spell = presence;
    return CastBuffSpellAction::isUseful();
}

Unit* CastHysteriaAction::GetTarget()
{
    if (!castOn.IsEmpty() && GetMSTimeDiffToNow(castMs) < HYSTERIA_NAMED_MS)
        return ObjectAccessor::GetUnit(*bot, castOn);

    if (!bot->GetGroup())
        return HysteriaRules::SelfTakes(bot->GetHealthPct()) && !bot->HasAura(SPELL_HYSTERIA) ? bot : nullptr;

    Unit* const target = AI_VALUE(Unit*, "current target");
    GuidVector const attackers = AI_VALUE(GuidVector, "attackers");
    for (Player* const member : ReachRule::MembersInReach(bot))
    {
        if (!member || member == bot || !member->IsAlive() || !HysteriaRules::MemberTakes(member->GetHealthPct()) ||
            member->HasAura(SPELL_HYSTERIA) || !PlayerbotAI::IsMelee(member) || !PlayerbotAI::IsDps(member))
            continue;
        Unit* const victim = member->GetVictim();
        if (!victim || !member->IsWithinMeleeRange(victim) ||
            bot->GetDistance(member) > sPlayerbotAIConfig.SpellDistance)
            continue;
        if (victim == target || std::find(attackers.begin(), attackers.end(), victim->GetGUID()) != attackers.end())
            return member;
    }
    return nullptr;
}

bool CastHysteriaAction::Execute(Event /*event*/)
{
    Unit* const target = GetTarget();
    if (!target || !botAI->CastSpell(spell, target))
        return false;
    castOn = target->GetGUID();
    castMs = getMSTime();
    return true;
}
