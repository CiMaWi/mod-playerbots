/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "DKTriggers.h"

#include <algorithm>
#include <string>

#include "BotSkill.h"
#include "DKActions.h"
#include "GenericTriggers.h"
#include "ItemUsable.h"
#include "PestilenceRules.h"
#include "PetRowRules.h"
#include "Playerbots.h"
#include "SharedDefines.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "ThreatValues.h"

namespace PestilenceRules = deathknight::PestilenceRules;
namespace RuneRules = deathknight::RuneRules;

static_assert(RuneRules::SLOTS == MAX_RUNES);
static_assert(RuneRules::BLOOD == RUNE_BLOOD && RuneRules::UNHOLY == RUNE_UNHOLY && RuneRules::FROST == RUNE_FROST &&
              RuneRules::DEATH == RUNE_DEATH);

namespace
{
RuneRules::Slots SlotsOf(Player* bot)
{
    RuneRules::Slots slots;
    for (uint8 i = 0; i < MAX_RUNES; ++i)
        slots[i] = {static_cast<uint8>(bot->GetCurrentRune(i)), bot->GetRuneCooldown(i)};
    return slots;
}

enum DeathKnightSpells : uint32
{
    SPELL_BLOOD_PLAGUE = 55078,
    SPELL_FROST_FEVER = 55095,
    SPELL_GLYPH_OF_DISEASE = 63334,
    SPELL_MASTER_OF_GHOULS = 52143
};

constexpr int32 GLYPH_WINDOW_MS = 5000;

int32 LeftOn(Unit* unit, uint32 spellId, Player* bot)
{
    Aura* const aura = unit->GetAura(spellId, bot->GetGUID());
    return aura ? aura->GetDuration() : 0;
}

PestilenceRules::Diseases DiseasesOn(Unit* unit, Player* bot)
{
    return {LeftOn(unit, SPELL_FROST_FEVER, bot), LeftOn(unit, SPELL_BLOOD_PLAGUE, bot)};
}

// spell_dk_death_grip refuses a player nearer than this (its CheckCast, which the cast gate does not run). A creature
// this near is on the bot in a second anyway
constexpr float GRIP_MIN_YARDS = 8.0f;

// A creature that runs from the fight: in panic, or to fetch help
bool RunsAway(Unit* unit)
{
    MovementGeneratorType const type = unit->GetMotionMaster()->GetCurrentMovementGeneratorType();
    return ThreatFleeing(unit) || type == ASSISTANCE_MOTION_TYPE;
}
}  // namespace

// The glyph renews both diseases for one blood rune; the window is wide enough that one of two blood runes,
// 10 s each, is likely to come ready in it, and lies above the disease rows' own lead
bool PestilenceGlyphTrigger::IsActive()
{
    Unit* const target = GetTarget();
    if (!target || !bot->HasAura(SPELL_GLYPH_OF_DISEASE))
        return false;

    PestilenceRules::Diseases const left = DiseasesOn(target, bot);
    return (left.frostFeverMs > 0 && left.frostFeverMs <= GLYPH_WINDOW_MS) ||
           (left.bloodPlagueMs > 0 && left.bloodPlagueMs <= GLYPH_WINDOW_MS);
}

bool DiseasesToSpreadTrigger::IsActive()
{
    Unit* const target = AI_VALUE(Unit*, "current target");
    uint32 const spellId = target ? AI_VALUE2(uint32, "spell id", "pestilence") : 0;
    if (!spellId || !PestilenceRules::Carries(DiseasesOn(target, bot)))
        return false;

    if (spellId != radiusId)
    {
        radiusId = spellId;
        radius = 0.0f;
        for (SpellEffectInfo const& effect : sSpellMgr->AssertSpellInfo(spellId)->GetEffects())
            if (effect.IsEffect() && effect.HasRadius())
                radius = std::max(radius, effect.CalcRadius(bot));
    }

    SpellInfo const* const frostFever = sSpellMgr->GetSpellInfo(SPELL_FROST_FEVER);
    SpellInfo const* const bloodPlague = sSpellMgr->GetSpellInfo(SPELL_BLOOD_PLAGUE);
    for (ObjectGuid const guid : AI_VALUE(GuidVector, "attackers"))
    {
        Unit* const unit = botAI->GetUnit(guid);
        if (!unit || unit == target || !unit->IsAlive())
            continue;
        PestilenceRules::Other other;
        other.inRadius = target->IsWithinDistInMap(unit, radius);
        other.healthPct = unit->GetHealthPct();
        other.diseases = DiseasesOn(unit, bot);
        other.takesFrostFever = !unit->IsImmunedToSpell(frostFever, bot);
        other.takesBloodPlague = !unit->IsImmunedToSpell(bloodPlague, bot);
        if (PestilenceRules::Wants(other))
            return true;
    }
    return false;
}

bool BloodRuneReadyTrigger::IsActive() { return RuneRules::Ready(SlotsOf(bot), RuneRules::BLOOD) > 0; }

bool BloodRuneCoolingTrigger::IsActive() { return RuneRules::BloodCooling(SlotsOf(bot)); }

bool FrostPairReadyTrigger::IsActive() { return RuneRules::PairReady(SlotsOf(bot), RuneRules::FROST); }

bool UnholyPairReadyTrigger::IsActive() { return RuneRules::PairReady(SlotsOf(bot), RuneRules::UNHOLY); }

bool NoRuneTrigger::IsActive()
{
    if (!RuneRules::NoneSoon(SlotsOf(bot)))
        return false;
    uint32 const spellId = AI_VALUE2(uint32, "spell id", "empower rune weapon");
    return spellId && ItemUse::BurstsNow(botAI, AI_VALUE(Unit*, "current target"), spellId);
}

bool NoGargoyleDueTrigger::IsActive()
{
    uint32 const spellId = AI_VALUE2(uint32, "spell id", "summon gargoyle");
    // nobody saves for a gargoyle that is overlooked (VS18a)
    if (!spellId || botAI->GetBotSkill().Overlooks(Overlook::Kind::Cooldown))
        return true;
    uint32 const runicPower = bot->GetPower(POWER_RUNIC_POWER) / 10;
    return !RuneRules::SavesForGargoyle(bot->GetSpellHistory()->GetRemainingCooldown(spellId), runicPower) ||
           !ItemUse::BurstsNow(botAI, AI_VALUE(Unit*, "current target"), spellId);
}

bool NoDecaySoonTrigger::IsActive()
{
    uint32 const spellId = AI_VALUE2(uint32, "spell id", "death and decay");
    if (!spellId || botAI->GetBotSkill().Overlooks(Overlook::Kind::Area))
        return true;
    return !hold.Holds(bot->GetSpellHistory()->GetRemainingCooldown(spellId), getMSTime(),
                       AI_VALUE(GuidVector, "attackers").size());
}

bool ChaserOfAMemberTrigger::IsActive()
{
    Unit* const chaser = AI_VALUE2(Unit*, "relieve target", "chains of ice");
    return chaser && chaser->GetVictim() && chaser->GetVictim() != bot;
}

bool GripWantedTrigger::IsActive()
{
    Unit* const target = AI_VALUE(Unit*, "current target");
    if (!target || bot->GetExactDist(target) < GRIP_MIN_YARDS)
        return false;
    return !bot->GetGroup() || target->GetCharmerOrOwnerPlayerOrPlayerItself();
}

bool TargetGetsAwayTrigger::IsActive()
{
    Unit* const target = AI_VALUE(Unit*, "current target");
    if (!target || bot->IsWithinMeleeRange(target))
        return false;
    // a feared enemy is held already
    bool const leaves = target->IsPlayer() || (RunsAway(target) && !target->HasAuraType(SPELL_AURA_MOD_FEAR));
    return leaves && !target->HasAuraType(SPELL_AURA_MOD_ROOT) && !target->HasAuraType(SPELL_AURA_MOD_DECREASE_SPEED);
}

bool GhoulMissingTrigger::IsActive()
{
    if (!bot->HasAura(SPELL_MASTER_OF_GHOULS))
        return false;
    PetRowRules::SummonFacts facts;
    facts.anyPet =
        !bot->GetMinionGUID().IsEmpty() || bot->GetPet() || bot->GetGuardianPet() || bot->GetFirstControlled();
    facts.mounted = AI_VALUE2(bool, "mounted", "self target");
    return PetRowRules::SummonDue(facts);
}

bool PresenceAtRestTrigger::IsActive()
{
    if (bot->IsInCombat() || AI_VALUE2(bool, "mounted", "self target"))
        return false;
    char const* const presence = CastPresenceAtRestAction::PresenceOf(botAI);
    return presence && AI_VALUE2(uint32, "spell id", presence) && !botAI->HasAura(presence, bot);
}
