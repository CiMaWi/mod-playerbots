/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Whether the bot can cast a spell now (CanCastSpell): the cast gate (CF.77, CastPayRules.h), the pet's cast (CF.90)
// and the test cast's refusal as a combat_reject reason; at the end what CastSpell asks before it casts. Split from
// PlayerbotAI.cpp by concern (CS16's ceiling)
#include <algorithm>
#include <optional>

#include "AiObjectContext.h"
#include "AmmoFit.h"
#include "AoeValues.h"
#include "AttackersValue.h"
#include "Awareness.h"
#include "BotEvents.h"
#include "BotRpgState.h"
#include "BotTactics.h"
#include "CastBreakRules.h"
#include "CastPayNow.h"
#include "CastPayRules.h"
#include "CastSource.h"
#include "CcState.h"
#include "CharmInfo.h"
#include "CombatRecord.h"
#include "CombatTarget.h"
#include "DBCStores.h"
#include "EnemyPicture.h"
#include "GroupClaimsBot.h"
#include "Item.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "PerfMonitor.h"
#include "Pet.h"
#include "PetCast.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "ReactionEngine.h"
#include "RogueOpeningRules.h"
#include "ServerFacade.h"
#include "SpecTableStrategy.h"
#include "Spell.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Steering.h"
#include "TacticHooks.h"
#include "Timer.h"
#include "Value.h"
#include "Without.h"

// The cast check's failure as a combat_reject reason (combat-foundation MEASURES §2.3)
static CombatTally::CastRefusal CastRefusalOf(SpellCastResult result)
{
    switch (result)
    {
        case SPELL_FAILED_LINE_OF_SIGHT:
            return CombatTally::CastRefusal::Sight;
        case SPELL_FAILED_NOT_READY:
            return CombatTally::CastRefusal::Cooldown;
        case SPELL_FAILED_TOO_CLOSE:
            return CombatTally::CastRefusal::Range;
        case SPELL_FAILED_NOT_KNOWN:
        case SPELL_FAILED_SPELL_UNAVAILABLE:
            return CombatTally::CastRefusal::NotKnown;
        case SPELL_FAILED_BAD_TARGETS:
        case SPELL_FAILED_BAD_IMPLICIT_TARGETS:
        case SPELL_FAILED_TARGETS_DEAD:
        case SPELL_FAILED_TARGET_ENEMY:
        case SPELL_FAILED_TARGET_FRIENDLY:
            return CombatTally::CastRefusal::Target;
        default:
            return CombatTally::CastRefusal::Impossible;
    }
}

bool PetCasts(Player const* bot, uint32 spellId)
{
    Pet* const pet = bot ? bot->GetPet() : nullptr;
    return spellId && pet && pet->HasSpell(spellId);
}

// The ranks of the pet spells the tables name (Sacrifice, Spell Lock, Devour Magic): the bot presses them on the pet
// bar (CF.90). The other pet spells reach CastSpell as an autocast toggle
bool PetBarSpell(uint32 spellId)
{
    switch (spellId)
    {
        case 7812:   // Sacrifice rank 1
        case 19438:  // Sacrifice rank 2
        case 19440:  // Sacrifice rank 3
        case 19441:  // Sacrifice rank 4
        case 19442:  // Sacrifice rank 5
        case 19443:  // Sacrifice rank 6
        case 27273:  // Sacrifice rank 7
        case 47985:  // Sacrifice rank 8
        case 47986:  // Sacrifice rank 9
        case 19244:  // Spell Lock rank 1
        case 19647:  // Spell Lock rank 2
        case 19505:  // Devour Magic rank 1
        case 19731:  // Devour Magic rank 2
        case 19734:  // Devour Magic rank 3
        case 19736:  // Devour Magic rank 4
        case 27276:  // Devour Magic rank 5
        case 27277:  // Devour Magic rank 6
        case 48011:  // Devour Magic rank 7
            return true;
        default:
            return false;
    }
}

// The pet's check as the core's pet action asks it (WorldSession::HandlePetActionHelper): the pet not casting, its
// owner alive, the pet's cooldown and global cooldown, then the cast from the pet (range, sight, silence)
static SpellCastResult PetCastCheck(Pet* pet, SpellInfo const* spellInfo, Unit* target)
{
    Spell* const spell = new Spell(pet, spellInfo, TRIGGERED_NONE);
    spell->LoadScripts();
    SpellCastResult const result = spell->CheckPetCast(target);
    delete spell;
    return result;
}

// Castable where the core's pet action casts: on OK and on "not in front", for the action turns the pet
static bool PetCastable(SpellCastResult result)
{
    return result == SPELL_CAST_OK || result == SPELL_FAILED_UNIT_NOT_INFRONT;
}

bool PetPressable(Pet* pet, SpellInfo const* spellInfo, Unit* target)
{
    return PetCastable(PetCastCheck(pet, spellInfo, target));
}

// The conditions under which the core's pending pet cast (Pet::CastPendingSpell) casts once the global cooldown ends:
// the spell off its own cooldown, the target in the pet's range and sight
bool PetWaitsForGlobalCooldown(Pet* pet, SpellInfo const* spellInfo, Unit* target)
{
    if (!pet || !spellInfo || !target || !spellInfo->StartRecoveryCategory || !pet->GetCharmInfo())
        return false;

    SpellHistory const* const history = pet->GetSpellHistory();
    if (history->HasCooldown(spellInfo->Id) || !history->HasGlobalCooldown(spellInfo))
        return false;

    float maxRange = pet->GetSpellMaxRangeForTarget(target, spellInfo);
    if (spellInfo->RangeEntry && spellInfo->RangeEntry->Flags == SPELL_RANGE_MELEE)
        maxRange -= 2 * MIN_MELEE_REACH;
    return pet->IsWithinLOSInMap(target) && pet->GetDistance(target) < maxRange;
}

static_assert(MAX_RUNES == CastPay::RUNE_SLOTS && RUNE_DEATH == CastPay::DEATH_RUNE);

// The weapon damage of a ranged weapon spell needs ammunition (Spell's attack type and CheckItems' branch)
static bool NeedsAmmo(SpellInfo const* spellInfo)
{
    bool const ranged =
        spellInfo->DmgClass == SPELL_DAMAGE_CLASS_RANGED
            ? spellInfo->IsRangedWeaponSpell()
            : spellInfo->DmgClass != SPELL_DAMAGE_CLASS_MELEE && spellInfo->HasAttribute(SPELL_ATTR2_AUTO_REPEAT);
    if (!ranged)
        return false;

    for (SpellEffectInfo const& effect : spellInfo->Effects)
        if (effect.Effect == SPELL_EFFECT_WEAPON_DAMAGE || effect.Effect == SPELL_EFFECT_WEAPON_DAMAGE_NOSCHOOL)
            return true;
    return false;
}

// CheckItems' ammunition test for the ranged weapon; a missing or broken weapon is the test cast's to refuse
static bool HasAmmo(Player* bot)
{
    Item* weapon = bot->GetWeaponForAttack(RANGED_ATTACK);
    if (!weapon || weapon->IsBroken())
        return true;

    uint32 const subClass = weapon->GetTemplate()->SubClass;
    switch (subClass)
    {
        case ITEM_SUBCLASS_WEAPON_THROWN:
            return bot->HasItemCount(weapon->GetEntry());
        case ITEM_SUBCLASS_WEAPON_GUN:
        case ITEM_SUBCLASS_WEAPON_BOW:
        case ITEM_SUBCLASS_WEAPON_CROSSBOW:
            return AmmoFit::Selected(bot, weapon->GetTemplate()) ||
                   (!bot->GetUInt32Value(PLAYER_AMMO_ID) && bot->HasAura(46699));  // Requires No Ammo
        default:
            return true;
    }
}

// The core's spell_warr_execute turns rage up to this much, the cost included, into damage
static constexpr uint32 SPELL_EXECUTE_RANK_1 = 5308;
static constexpr int32 EXECUTE_RAGE_MAX = 300;
static constexpr uint32 SPELL_SUDDEN_DEATH_PROC = 52437;
static constexpr uint32 SPELL_SUDDEN_DEATH_RANK_1 = 29723;

// What Execute's effect takes beyond the cost; under Sudden Death it leaves the talent's rage (negative: it refills)
static int32 ExecuteExtraRage(Player* bot, int32 cost)
{
    int32 kept = 0;
    if (bot->HasAura(SPELL_SUDDEN_DEATH_PROC))
        if (Aura* const talent = bot->GetAuraOfRankedSpell(SPELL_SUDDEN_DEATH_RANK_1))
            kept = talent->GetSpellInfo()->Effects[EFFECT_1].CalcValue() * 10;

    return std::min(EXECUTE_RAGE_MAX - cost, static_cast<int32>(bot->GetPower(POWER_RAGE)) - cost - kept);
}

// The cast gate's reading of the bot (CF.77; CastPayRules.h): what Spell::CheckItems, CheckPower and CheckRuneCost
// would ask at the cast, without a spell object (a modifier applies, no charge is used)
CastPay::Cost CastCostOf(Player* bot, SpellInfo const* spellInfo, Item* castItem)
{
    CastPay::Cost cost;
    cost.cheatPower = bot->GetCommandStatus(CHEAT_POWER);
    cost.itemCast = castItem != nullptr;
    if (!cost.cheatPower && !cost.itemCast)
    {
        if (spellInfo->PowerType == POWER_HEALTH)
        {
            cost.power = CastPay::Resource::Health;
            cost.cost = spellInfo->CalcPowerCost(bot, spellInfo->GetSchoolMask());
            cost.current = bot->GetHealth();
        }
        else if (spellInfo->PowerType < MAX_POWERS)
        {
            Powers const power = Powers(spellInfo->PowerType);
            cost.power = static_cast<CastPay::Resource>(power);
            cost.cost = spellInfo->CalcPowerCost(bot, spellInfo->GetSchoolMask());
            cost.current = bot->GetPower(power);
            if (power == POWER_RAGE && spellInfo->GetFirstRankSpell()->Id == SPELL_EXECUTE_RANK_1)
                cost.extra = ExecuteExtraRage(bot, cost.cost);
        }

        SpellRuneCostEntry const* runes = spellInfo->PowerType == POWER_RUNE && spellInfo->RuneCostID &&
                                                  bot->IsClass(CLASS_DEATH_KNIGHT, CLASS_CONTEXT_ABILITY)
                                              ? sSpellRuneCostStore.LookupEntry(spellInfo->RuneCostID)
                                              : nullptr;
        if (runes && !runes->NoRuneCost())
        {
            cost.runeCost = true;
            for (uint32 i = 0; i < CastPay::RUNE_KINDS; ++i)
            {
                int32 count = runes->RuneCost[i];
                bot->ApplySpellMod(spellInfo->Id, SPELLMOD_COST, count);
                cost.runes[i] = count;
            }
            for (uint8 i = 0; i < MAX_RUNES; ++i)
                cost.slots[i] = {static_cast<uint8>(bot->GetCurrentRune(i)), bot->GetRuneCooldown(i) == 0};
        }
    }

    cost.reagentFree =
        (castItem && castItem->GetTemplate()->HasFlag(ITEM_FLAG_NO_REAGENT_COST)) || bot->CanNoReagentCast(spellInfo);
    for (uint32 i = 0; !cost.reagentFree && cost.reagentsHeld && i < MAX_SPELL_REAGENTS; ++i)
    {
        if (spellInfo->Reagent[i] <= 0)
            continue;
        uint32 const item = spellInfo->Reagent[i];
        // a cast item that is its own reagent: CheckItems counts its charges
        if (castItem && castItem->GetEntry() == item)
            continue;
        cost.reagentsHeld = bot->HasItemCount(item, spellInfo->ReagentCount[i]);
    }

    cost.needsAmmo = NeedsAmmo(spellInfo);
    if (cost.needsAmmo)
        cost.hasAmmo = HasAmmo(bot);
    return cost;
}

// The cast gate (CF.77, INTERFACE §3.1), before every test cast of the bot's own spells: false when the bot cannot pay
// for the spell now, the refusal set (power_gate or reagents) and noted with its resource; a power or rune lack is
// also the fight tally's evidence of waiting (the power gate's note, in its points)
static bool CanPayFor(Player* bot, SpellInfo const* spellInfo, Item* castItem, CombatTally::CastRefusal& refusal,
                      CombatTally::PowerGate& gate)
{
    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_TOTAL, "Cast gate", nullptr) : nullptr;
    CastPay::Cost const cost = CastCostOf(bot, spellInfo, castItem);
    std::optional<CastPay::Resource> const lack = CastPay::FirstLack(cost);
    if (lack)
    {
        uint32 const now = getMSTime();
        refusal = CastPay::RefusalOf(*lack);
        gate.Refused(*lack, now);
        if (refusal == CombatTally::CastRefusal::PowerGate)
        {
            uint32 max = 0;
            if (*lack == CastPay::Resource::Health)
                max = bot->GetMaxHealth();
            else if (static_cast<uint32>(*lack) < MAX_POWERS)
                max = bot->GetMaxPower(static_cast<Powers>(*lack));
            gate.Note(*lack, CastPay::NotePoints(*lack, static_cast<uint32>(std::max(cost.cost, 0)), max), now);
        }
    }

    if (pmo)
        pmo->finish();
    return !lack;
}

bool CanPayNow(Player* bot, SpellInfo const* spellInfo)
{
    return bot && spellInfo && !CastPay::FirstLack(CastCostOf(bot, spellInfo, nullptr));
}

bool AuraBarsCast(Player const* bot, SpellInfo const* spellInfo)
{
    return spellInfo && ((spellInfo->ExcludeCasterAuraSpell && bot->HasAura(spellInfo->ExcludeCasterAuraSpell)) ||
                         (spellInfo->ExcludeTargetAuraSpell && bot->HasAura(spellInfo->ExcludeTargetAuraSpell)));
}

// The "Cast test" row (CF.194, N2; CF.198): a test cast of the bot's own spell, the spell object and CheckCast only
// (the `item for spell` look-up is read before it), beside "Cast gate"
static PerfMonitorOperation* StartCastTest()
{
    return PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_TOTAL, "Cast test", nullptr) : nullptr;
}

// The combat table's row whose action the engine tests now, or an escape pressed outside them; null for any other cast
static spec::Row const* CastRow(PlayerbotAI* botAI)
{
    std::string_view name;
    size_t index = 0;
    std::string const* const source = botAI->rpgState->castSource;
    if (source == &ESCAPE_PRESS_SOURCE)
        return &AreaRules::ESCAPE_PRESS_ROW;
    if (!source || !spec::ParseRowSource(*source, name, index))
        return nullptr;
    SpecTableStrategy* const strategy =
        dynamic_cast<SpecTableStrategy*>(botAI->GetStrategy(std::string(name), BOT_STATE_COMBAT));
    return strategy && index < strategy->Table().count ? &strategy->Table().rows[index] : nullptr;
}

// CF.169 (1), CF.300, CF.302: while the fight has a free enemy, a spell is refused when the core's own search of its
// damaging area finds a unit under a control damage breaks. KD.7: an attack is refused when its area holds an idle
// creature, in a fight or not. The "Cast area gate" row times the placement and the search
static bool AreaGateRefuses(PlayerbotAI* botAI, SpellInfo const* spellInfo, Unit* target, AreaRules::Point const* point)
{
    bool const freeEnemy = AttackersValue::FreeEnemy(botAI);
    PerfMonitorOperation* const pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_TOTAL, "Cast area gate", nullptr) : nullptr;
    HeldInArea found;
    AreaRules::Tally tally;
    tally.controlled = HeldInCastArea(botAI, spellInfo, target, point, freeEnemy ? 1 : 0, true, found) > 0;
    tally.idle = found.idle;
    bool const refuses = AreaRules::GateRefuses(tally, freeEnemy, [botAI]() { return CastRow(botAI); });
    if (pmo)
        pmo->finish();
    return refuses;
}

bool PlayerbotAI::CanCastSpell(std::string const name, Unit* target, Item* itemTarget)
{
    return CanCastSpell(aiObjectContext->GetValue<uint32>("spell id", name)->Get(), target, true, itemTarget);
}

bool PlayerbotAI::CanCastSpell(uint32 spellid, Unit* target, bool checkHasSpell, Item* itemTarget, Item* castItem)
{
    if (!spellid)
    {
        if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
            LOG_DEBUG("playerbots", "Can cast spell failed. No spellid. - spellid: {}, bot name: {}", spellid, bot->GetName());

        castRefusal = CombatTally::CastRefusal::NotKnown;
        return false;
    }

    // VT17: a test's side plays without this kind of spell; the engine then takes the action's alternatives
    // awareness-6 AY6: a promised hold comes before the first blow
    if (LeftOutSpell(spellid) || OpenerFirst(spellid) || Awareness::HoldBars(this, spellid, target))
    {
        castRefusal = CombatTally::CastRefusal::Impossible;
        return false;
    }

    // Stun, confusion and fear are judged by Spell::CheckCasterAuras in the test cast below (the spell's own flags, an
    // immunity it grants); no flag allows a cast while jumping or charging
    if (bot->HasUnitState(UNIT_STATE_LOST_CONTROL & ~UNIT_STATE_CONTROLLED))
    {
        if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
            LOG_DEBUG("playerbots", "Can cast spell failed. Jumping or charging. - spellid: {}, bot name: {}", spellid,
                      bot->GetName());

        castRefusal = CombatTally::CastRefusal::Impossible;
        return false;
    }

    if (!target)
        target = bot;

    if (!IsValidUnit(target))
    {
        castRefusal = CombatTally::CastRefusal::Target;
        return false;
    }

    // No spell aimed at the spirit form helps it, neither the priest's own nor a mate's. Areas reach others, and the
    // priest's own casts that aim at no unit (Divine Hymn, Lightwell) stay
    if (target->HasSpiritOfRedemptionAura())
    {
        SpellInfo const* const info = sSpellMgr->GetSpellInfo(spellid);
        bool const aimsAtNone =
            info && target == bot && !info->NeedsExplicitUnitTarget() && !info->HasEffect(SPELL_EFFECT_HEAL);
        if (!info || (!info->IsAffectingArea() && !aimsAtNone))
        {
            castRefusal = CombatTally::CastRefusal::Target;
            return false;
        }
    }

    // A spell the pet has is the pet's cast (CF.90): one the bot presses on the pet bar is asked as the core's pet
    // action asks it, from where the pet stands (a table row sends it nowhere); the others are an autocast toggle
    if (PetCasts(bot, spellid))
    {
        SpellInfo const* const petSpell = PetBarSpell(spellid) ? sSpellMgr->GetSpellInfo(spellid) : nullptr;
        if (!petSpell)
            return true;
        SpellCastResult const result = PetCastCheck(bot->GetPet(), petSpell, target);
        if (PetCastable(result))
            return true;
        // the pet's global cooldown alone: the press waits for it (KC.41, CastSpell's pending pet cast)
        if (result == SPELL_FAILED_NOT_READY && PetWaitsForGlobalCooldown(bot->GetPet(), petSpell, target))
            return true;
        switch (result)
        {
            case SPELL_FAILED_NOT_READY:
                castRefusal = CombatTally::CastRefusal::Cooldown;
                break;
            case SPELL_FAILED_OUT_OF_RANGE:
            case SPELL_FAILED_LINE_OF_SIGHT:
                castRefusal = CombatTally::CastRefusal::Range;
                break;
            default:
                castRefusal = CombatTally::CastRefusal::Impossible;
                break;
        }
        return false;
    }

    if (checkHasSpell && !bot->HasSpell(spellid))
    {
        if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
            LOG_DEBUG("playerbots", "Can cast spell failed. Bot not has spell. - target name: {}, spellid: {}, bot name: {}",
                target->GetName(), spellid, bot->GetName());

        castRefusal = CombatTally::CastRefusal::NotKnown;
        return false;
    }

    // A reaction that breaks the own cast passes the channel: the channel stops before it is cast (CF.81)
    bool const breakAsk = reactionEngine && reactionEngine->AsksToBreak();
    if (!breakAsk && bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL) != nullptr)
    {
        if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
            LOG_DEBUG("playerbots", "CanCastSpell() target name: {}, spellid: {}, bot name: {}, failed because has current channeled spell",
                target->GetName(), spellid, bot->GetName());

        castRefusal = CombatTally::CastRefusal::Impossible;
        return false;
    }

    if (bot->GetSpellHistory()->HasCooldown(spellid))
    {
        if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
            LOG_DEBUG("playerbots", "Can cast spell failed. Spell not has cooldown. - target name: {}, spellid: {}, bot name: {}",
                target->GetName(), spellid, bot->GetName());

        castRefusal = CombatTally::CastRefusal::Cooldown;
        // LI27h: the bot wanted it, so it looks again once it is ready (in a fight the scheduler reads every cooldown)
        if (uint32 const left = bot->IsInCombat() ? 0 : bot->GetSpellHistory()->GetRemainingCooldown(spellid))
            LookAt(BotEvents::Due::Cooldown, left);
        return false;
    }

    SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellid);
    if (!spellInfo)
    {
        if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
            LOG_DEBUG("playerbots", "Can cast spell failed. No spellInfo. - target name: {}, spellid: {}, bot name: {}",
                target->GetName(), spellid, bot->GetName());

        castRefusal = CombatTally::CastRefusal::NotKnown;
        return false;
    }

    if ((bot->GetShapeshiftForm() == FORM_FLIGHT || bot->GetShapeshiftForm() == FORM_FLIGHT_EPIC) && !bot->IsInCombat())
    {
        if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
            LOG_DEBUG("playerbots", "Can cast spell failed. In flight form (not in combat). - target name: {}, spellid: {}, bot name: {}",
                target->GetName(), spellid, bot->GetName());

        castRefusal = CombatTally::CastRefusal::Impossible;
        return false;
    }

    uint32 CastingTime = !spellInfo->IsChanneled() ? spellInfo->CalcCastTime(bot) : spellInfo->GetDuration();
    // bool interruptOnMove = spellInfo->InterruptFlags & SPELL_INTERRUPT_FLAG_MOVEMENT;
    if ((CastingTime || spellInfo->IsAutoRepeatRangedSpell()) && bot->isMoving())
    {
        if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
            LOG_DEBUG("playerbots", "Casting time and bot is moving - target name: {}, spellid: {}, bot name: {}",
                target->GetName(), spellid, bot->GetName());

        castRefusal = CombatTally::CastRefusal::Impossible;
        return false;
    }

    if (!itemTarget)
    {
        // Exception for Deep Freeze (44572) - allow cast for damage on immune targets (e.g., bosses)
        // KC29: a friend is asked again with the caster named, since a shield like Divine Shield stops no friend's heal
        if (target->IsImmunedToSpell(spellInfo) &&
            (!bot->IsFriendlyTo(target) || target->IsImmunedToSpell(spellInfo, bot)))
        {
            // KE4a: a creature immune to the tool's own effects whose running cast the core's extra interrupt stops
            // (the pet's spells returned above)
            bool const stopsCast = target->IsCreature() && !target->IsCharmedOwnedByPlayerOrPlayer() &&
                                   GroupClaims::StopsCast(spellInfo, target, bot);
            // Deep Freeze; Shattering Throw (64382), which removes the immunity
            if (spellid != 44572 && spellid != 64382 && !stopsCast)
            {
                if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
                    LOG_DEBUG("playerbots", "target is immuned to spell - target name: {}, spellid: {}, bot name: {}",
                        target->GetName(), spellid, bot->GetName());

                castRefusal = CombatTally::CastRefusal::Target;
                return false;
            }
            // Otherwise, allow Deep Freeze even if immune
        }

        // VM: a shield the bot has seen on an enemy player reflects, deflects or takes up this spell: for its few
        // seconds the engine goes on to what works, another target among it
        if (target != bot && EnemyPicture::TurnsAway(this, target, spellInfo))
        {
            castRefusal = CombatTally::CastRefusal::Target;
            return false;
        }

        // A spell with no unit aim still reaches the others around it
        if (spellInfo->NeedsExplicitUnitTarget() && CombatTarget::EvadesSpell(bot, target, spellInfo))
        {
            castRefusal = CombatTally::CastRefusal::Target;
            return false;
        }

        if (bot != target && ServerFacade::instance().GetDistance2d(bot, target) > sPlayerbotAIConfig.SightDistance)
        {
            if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
                LOG_DEBUG("playerbots", "target is out of sight distance - target name: {}, spellid: {}, bot name: {}",
                    target->GetName(), spellid, bot->GetName());

            castRefusal = CombatTally::CastRefusal::Range;
            return false;
        }
    }

    if (!CanPayFor(bot, spellInfo, castItem, castRefusal, powerGate))
        return false;

    // CF.169 (1): no damage of the bot starts on a unit held by a control damage breaks while the fight has a free
    // enemy, and no attack wakes an idle creature (KD.7); an area spell asks both here at its own centre (CF.300)
    if (AreaGateRefuses(this, spellInfo, target, nullptr))
    {
        castRefusal = CombatTally::CastRefusal::Held;
        return false;
    }

    Unit* oldSel = bot->GetSelectedUnit();
    // A break while the own cast prepares ends that cast's GCD (Spell::cancel): a reaction's test skips it (CF.81)
    Spell const* const preparing = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    bool const gcdEnds =
        breakAsk && preparing && preparing->getState() == SPELL_STATE_PREPARING && CastBreak::BreakEndsGcd(false);
    // TRIGGERED_IGNORE_POWER_AND_REAGENT_COST: the test cast does not call CheckPower, whose spell mods would use a
    // buff's charge (e.g. dk freezing fog for howling blast); the cast gate above asks the cost without a spell object
    if (itemTarget == nullptr)
        itemTarget = aiObjectContext->GetValue<Item*>("item for spell", spellid)->Get();

    PerfMonitorOperation* const testPmo = StartCastTest();
    Spell* spell = new Spell(bot, spellInfo,
                             gcdEnds ? TriggerCastFlags(TRIGGERED_IGNORE_POWER_AND_REAGENT_COST | TRIGGERED_IGNORE_GCD)
                                     : TRIGGERED_IGNORE_POWER_AND_REAGENT_COST);

    spell->m_targets.SetUnitTarget(target);
    spell->m_CastItem = castItem;
    spell->m_targets.SetItemTarget(itemTarget);
    // The spell's own script may refuse it too (Survival Instincts out of the feral forms); prepare loads it as well
    spell->LoadScripts();
    SpellCastResult result = spell->CheckCast(true);
    delete spell;
    if (testPmo)
        testPmo->finish();

    // if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
    // {
    //     if (result != SPELL_FAILED_NOT_READY && result != SPELL_CAST_OK)
    //         LOG_DEBUG("playerbots", "CanCastSpell - target name: {}, spellid: {}, bot name: {}, result: {}",
    //             target->GetName(), spellid, bot->GetName(), result);
    // }

    if (oldSel)
        bot->SetSelection(oldSel->GetGUID());

    switch (result)
    {
        case SPELL_FAILED_OUT_OF_RANGE:
            // A reaction that breaks the own cast is cast the moment the cast stops and cannot walk into range first:
            // out of range it would break the cast for nothing, again on every tick (CF11 review)
            // An auto-repeat shot starts out of range too and the core cancels it at its first update: no success (FP8)
            if (!breakAsk && !spellInfo->IsAutoRepeatRangedSpell())
                return true;
            castRefusal = CombatTally::CastRefusal::Range;
            return false;
        case SPELL_FAILED_NOT_INFRONT:
        case SPELL_FAILED_NOT_STANDING:
        case SPELL_FAILED_UNIT_NOT_INFRONT:
        case SPELL_FAILED_MOVING:
        case SPELL_FAILED_TRY_AGAIN:
        case SPELL_CAST_OK:
        case SPELL_FAILED_NOT_SHAPESHIFT:
            return true;
        default:
            if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
                LOG_DEBUG("playerbots", "CanCastSpell Check Failed. - target name: {}, spellid: {}, bot name: {}, result: {}",
                    target->GetName(), spellid, bot->GetName(), result);

            castRefusal = CastRefusalOf(result);
            // AU60a: an interrupt refused because the bot stands closer than its least range (a hunter's in the dead
            // zone) is the fact that the bot needs distance (FightBack, the ranged triggers' victim condition)
            if (result == SPELL_FAILED_TOO_CLOSE &&
                (spellInfo->HasEffect(SPELL_EFFECT_INTERRUPT_CAST) || spellInfo->HasAura(SPELL_AURA_MOD_SILENCE)))
                Steering::NoteTooClose(this);
            return false;
    }
}

bool PlayerbotAI::CanCastSpell(uint32 spellid, GameObject* goTarget, bool checkHasSpell, Item* castItem)
{
    if (!spellid)
        return false;

    if (bot->HasUnitState(UNIT_STATE_LOST_CONTROL))
        return false;

    Pet* pet = bot->GetPet();
    if (pet && pet->HasSpell(spellid))
        return true;

    if (checkHasSpell && !bot->HasSpell(spellid))
        return false;

    if (bot->GetSpellHistory()->HasCooldown(spellid))
        return false;

    SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellid);
    if (!spellInfo)
        return false;

    int32 CastingTime = !spellInfo->IsChanneled() ? spellInfo->CalcCastTime(bot) : spellInfo->GetDuration();
    if (CastingTime > 0 && bot->isMoving())
        return false;

    if (ServerFacade::instance().GetDistance2d(bot, goTarget) > sPlayerbotAIConfig.SightDistance)
        return false;

    if (!CanPayFor(bot, spellInfo, castItem, castRefusal, powerGate))
        return false;

    // ObjectGuid oldSel = bot->GetTarget();
    // bot->SetTarget(goTarget->GetGUID());
    Item* item = aiObjectContext->GetValue<Item*>("item for spell", spellid)->Get();
    PerfMonitorOperation* const testPmo = StartCastTest();
    Spell* spell = new Spell(bot, spellInfo, TRIGGERED_NONE);

    spell->m_CastItem = castItem;
    spell->m_targets.SetGOTarget(goTarget);
    spell->m_targets.SetItemTarget(item);

    SpellCastResult result = spell->CheckCast(true);
    delete spell;
    if (testPmo)
        testPmo->finish();
    // if (oldSel)
    //     bot->SetTarget(oldSel);

    switch (result)
    {
        case SPELL_FAILED_NOT_INFRONT:
        case SPELL_FAILED_NOT_STANDING:
        case SPELL_FAILED_UNIT_NOT_INFRONT:
        case SPELL_FAILED_MOVING:
        case SPELL_FAILED_TRY_AGAIN:
        case SPELL_CAST_OK:
            return true;
        default:
            break;
    }

    return false;
}

bool PlayerbotAI::CanCastSpell(uint32 spellid, float x, float y, float z, bool checkHasSpell, Item* itemTarget)
{
    if (!spellid || LeftOutSpell(spellid) || OpenerFirst(spellid) || Awareness::HoldBars(this, spellid, nullptr))
        return false;

    Pet* pet = bot->GetPet();
    if (pet && pet->HasSpell(spellid))
        return true;

    if (checkHasSpell && !bot->HasSpell(spellid))
        return false;

    if (bot->GetSpellHistory()->HasCooldown(spellid))
        return false;

    SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellid);
    if (!spellInfo)
        return false;

    if (!itemTarget)
    {
        if (bot->GetDistance(x, y, z) > sPlayerbotAIConfig.SightDistance)
            return false;
    }

    if (!CanPayFor(bot, spellInfo, nullptr, castRefusal, powerGate))
        return false;

    // CF.169 (1), KD.7, as the unit overload: an area at the point
    AreaRules::Point const point{x, y, z};
    if (AreaGateRefuses(this, spellInfo, nullptr, &point))
    {
        castRefusal = CombatTally::CastRefusal::Held;
        return false;
    }

    Item* item = itemTarget ? itemTarget : aiObjectContext->GetValue<Item*>("item for spell", spellid)->Get();
    PerfMonitorOperation* const testPmo = StartCastTest();
    Spell* spell = new Spell(bot, spellInfo, TRIGGERED_NONE);

    spell->m_targets.SetDst(x, y, z, 0.f);
    spell->m_targets.SetItemTarget(item);

    SpellCastResult result = spell->CheckCast(true);
    delete spell;
    if (testPmo)
        testPmo->finish();

    switch (result)
    {
        case SPELL_FAILED_NOT_INFRONT:
        case SPELL_FAILED_NOT_STANDING:
        case SPELL_FAILED_UNIT_NOT_INFRONT:
        case SPELL_FAILED_MOVING:
        case SPELL_FAILED_TRY_AGAIN:
        case SPELL_CAST_OK:
            return true;
        default:
            return false;
    }
}

bool PlayerbotAI::OpenerFirst(uint32 spellId)
{
    if (!bot->IsClass(CLASS_ROGUE) || !bot->HasStealthAura())
        return false;
    Unit* const target = aiObjectContext->GetValue<Unit*>("current target")->Get();
    SpellInfo const* const info = sSpellMgr->GetSpellInfo(spellId);
    if (!target || !target->IsAlive() || !bot->IsValidAttackTarget(target) || !info ||
        info->HasAttribute(SPELL_ATTR0_ONLY_STEALTHED) || info->HasAttribute(SPELL_ATTR1_ALLOW_WHILE_STEALTHED))
        return false;
    bool const onPlayer = target->IsPlayer();
    bool const melee = info->RangeEntry && info->RangeEntry->Flags == SPELL_RANGE_MELEE;
    auto const knows = [this](char const* spell)
    { return aiObjectContext->GetValue<uint32>("spell id", spell)->Get() != 0; };
    bool const openerKnown = !onPlayer && melee && (knows("ambush") || knows("garrote") || knows("cheap shot"));
    // A spell that is not held must not touch the hold's clock
    if (!rogue::HoldsForOpener(onPlayer, melee, openerKnown))
        return false;
    bool const inReach = bot->IsWithinMeleeRange(target);
    bool const waits = aiObjectContext->GetValue<rogue::OpeningHold>("opening hold")
                           ->RefGet()
                           .Waits(inReach, bot->GetPower(POWER_ENERGY), getMSTime());
    // In reach the wait is a matter of seconds, and nothing tells the bot of its end
    if (waits && inReach)
        LookAgainIn(BotEvents::STEP_CHECK_MS);
    return waits;
}

bool PlayerbotAI::LeftOutSpell(uint32 spellId) const
{
    uint32 const kinds = Without::Kinds(this);
    if (!kinds)
        return false;
    SpellInfo const* const info = sSpellMgr->GetSpellInfo(spellId);
    if (!info)
        return false;
    uint32 const spellKinds =
        CombatRecord::KnownOf(bot, info).kinds | (Without::BreakerSpell(spellId) ? Without::TRINKET : 0u);
    return (spellKinds & kinds) != 0;
}
