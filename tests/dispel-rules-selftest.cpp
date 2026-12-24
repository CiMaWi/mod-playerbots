/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the dispels by harm (src/Bot/Engine/DispelRules.h, combat-foundation CF18b, CF.276 to CF.283)
// over the facts of the fixture's effects (CF.284 (1)): the tiers, what is no candidate, the mana gate, the rank, a
// row's lead and what a dispel removes. Exit code 1 on a failed check.
#include <array>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <string>

#include "DispelRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    std::cout << "FAIL: " << what << "\n";
}

using namespace DispelRules;
using namespace CombatKinds::Data;

constexpr std::uint32_t MAGIC = static_cast<std::uint32_t>(DISPEL_TYPE_MAGIC);
constexpr std::uint32_t CURSE = static_cast<std::uint32_t>(DISPEL_TYPE_CURSE);
constexpr std::uint32_t DISEASE = static_cast<std::uint32_t>(DISPEL_TYPE_DISEASE);
constexpr std::uint32_t POISON = static_cast<std::uint32_t>(DISPEL_TYPE_POISON);
constexpr std::uint32_t AURA_MOD_STAT = 29;
constexpr std::uint32_t AURA_MOD_DAMAGE_DONE = 13;
constexpr std::uint64_t MAX_HEALTH = 10000;
constexpr std::int32_t LONG_MS = 150000;
constexpr std::uint64_t SNARE_BIT = 1ULL << MECHANIC_SNARE;
constexpr std::uint64_t ROOT_BIT = 1ULL << MECHANIC_ROOT;
constexpr std::uint64_t STUN_BIT = 1ULL << MECHANIC_STUN;

AuraFacts Aura(std::uint32_t aura, std::int32_t leftMs = LONG_MS, std::uint64_t mechanics = 0)
{
    AuraFacts facts;
    facts.effects[0] = EffectFacts{aura, 0, 0};
    facts.leftMs = leftMs;
    facts.mechanics = mechanics;
    return facts;
}

// A damage over time: its amount per tick and the ticks to come
AuraFacts Dot(std::uint32_t aura, std::int32_t perTick, std::uint32_t ticksLeft, std::int32_t leftMs = 24000)
{
    AuraFacts facts;
    facts.effects[0] = EffectFacts{aura, perTick, ticksLeft};
    facts.leftMs = leftMs;
    return facts;
}

AuraFacts Buff(std::uint32_t aura)
{
    AuraFacts facts = Aura(aura);
    facts.positive = true;
    return facts;
}

UnitFacts Friend(bool self = false)
{
    UnitFacts unit;
    unit.maxHealth = MAX_HEALTH;
    unit.self = self;
    return unit;
}

UnitFacts Enemy()
{
    UnitFacts unit = Friend();
    unit.friendly = false;
    return unit;
}

Tier OnFriend(AuraFacts const& aura, std::uint32_t type = MAGIC) { return AuraTier(aura, Friend(), type, 0, true); }

// CF.276 (1): the friend's tiers over the fixture's effects
void TierChecks()
{
    Check(OnFriend(Aura(AURA_MOD_STUN)) == Tier::Control, "stun 853 with 150 s left is Control");
    Check(OnFriend(Aura(AURA_MOD_STUN, 1500)) == Tier::Rest, "stun 853 with 1.5 s left ends before a press: Rest");
    Check(OnFriend(Aura(AURA_MOD_STUN, 2000)) == Tier::Control, "a control with exactly 2 s left is Control");
    Check(OnFriend(Aura(AURA_MOD_STUN, -1)) == Tier::Control, "a control without an end is Control");
    Check(OnFriend(Aura(AURA_MOD_FEAR)) == Tier::Control, "fear 5782 is Control");
    Check(OnFriend(Aura(AURA_MOD_CONFUSE)) == Tier::Control, "polymorph 118 (confuse) is Control");
    Check(OnFriend(Aura(AURA_MOD_CHARM)) == Tier::Control && OnFriend(Aura(AURA_MOD_POSSESS)) == Tier::Control,
          "charm and possess are Control");
    Check(OnFriend(Aura(AURA_MOD_DECREASE_SPEED, LONG_MS, SNARE_BIT)) == Tier::Hinder, "slow 120 is Hinder");
    Check(OnFriend(Aura(AURA_MOD_ROOT, LONG_MS, ROOT_BIT)) == Tier::Hinder, "root 122 is Hinder, not Control");
    Check(OnFriend(Aura(AURA_MOD_SILENCE)) == Tier::Hinder, "silence 15487 is Hinder, not Control");
    Check(OnFriend(Aura(AURA_MOD_PACIFY)) == Tier::Hinder && OnFriend(Aura(AURA_MOD_PACIFY_SILENCE)) == Tier::Hinder,
          "pacify and pacify-silence are Hinder");
    Check(OnFriend(Aura(AURA_MOD_ROOT, 1500)) == Tier::Hinder, "a short root stays Hinder (the 2 s line is Control's)");
    Check(OnFriend(Aura(AURA_MOD_DAMAGE_DONE)) == Tier::Rest, "curse 702 (no harm aura) is Rest");

    // 21068 (magic), 980 (curse), 2944 (disease leech) on either side of 20 % and on it: 2000 of 10000
    Check(OnFriend(Dot(AURA_PERIODIC_DAMAGE, 250, 8)) == Tier::Heavy, "21068 with 20 % left is heavy (on the line)");
    Check(OnFriend(Dot(AURA_PERIODIC_DAMAGE, 249, 8)) == Tier::Rest, "21068 with less than 20 % left is Rest");
    Check(OnFriend(Dot(AURA_PERIODIC_DAMAGE, 300, 8), CURSE) == Tier::Heavy, "980 with more than 20 % left is heavy");
    Check(OnFriend(Dot(AURA_PERIODIC_DAMAGE, 300, 6), CURSE) == Tier::Rest,
          "980 with its later ticks gone (less than 20 % left) is Rest");
    Check(OnFriend(Dot(AURA_PERIODIC_LEECH, 400, 5), DISEASE) == Tier::Heavy, "2944 (leech) with 20 % left is heavy");
    Check(OnFriend(Dot(AURA_PERIODIC_LEECH, 399, 5), DISEASE) == Tier::Rest, "2944 below 20 % is Rest");
    Check(OnFriend(Dot(AURA_PERIODIC_DAMAGE_PERCENT, 5, 4)) == Tier::Heavy,
          "a percent damage aura (89) of 5 % times 4 ticks is heavy");
    Check(OnFriend(Dot(AURA_PERIODIC_DAMAGE_PERCENT, 5, 3)) == Tier::Rest, "15 % in percent ticks is Rest");
    Check(OnFriend(Dot(AURA_PERIODIC_DAMAGE, 1, 0, -1)) == Tier::Heavy, "a damage aura without an end is heavy");
    Check(OnFriend(Dot(AURA_PERIODIC_DAMAGE, -500, 8)) == Tier::Rest, "a negative amount does no damage");

    AuraFacts stunDamage = Dot(AURA_PERIODIC_DAMAGE, 1, 1, LONG_MS);
    stunDamage.effects[1] = EffectFacts{AURA_MOD_STUN, 0, 0};
    Check(OnFriend(stunDamage) == Tier::Control, "a stun with a damage effect first is Control: the worst effect");
    AuraFacts slowStun = Aura(AURA_MOD_DECREASE_SPEED);
    slowStun.effects[2] = EffectFacts{AURA_MOD_STUN, 0, 0};
    Check(OnFriend(slowStun) == Tier::Control, "the third effect counts too");
    AuraFacts dotSlow = Dot(AURA_PERIODIC_DAMAGE, 10, 2);
    dotSlow.effects[1] = EffectFacts{AURA_MOD_DECREASE_SPEED, -50, 0};
    Check(OnFriend(dotSlow) == Tier::Hinder, "a light damage over time with a slow is Hinder");

    // CF.279 (1): an enemy's buffs by their harm to us
    auto const onEnemy = [](AuraFacts const& aura) { return AuraTier(aura, Enemy(), MAGIC, 0, true); };
    Check(onEnemy(Buff(AURA_SCHOOL_IMMUNITY)) == Tier::Control, "immunity 642 on an enemy ranks with Control");
    Check(
        onEnemy(Buff(AURA_DAMAGE_IMMUNITY)) == Tier::Control && onEnemy(Buff(AURA_MECHANIC_IMMUNITY)) == Tier::Control,
        "damage and mechanic immunity rank with Control");
    Check(onEnemy(Buff(AURA_SCHOOL_ABSORB)) == Tier::Heavy, "absorb 17 on an enemy is the heavy tier");
    Check(onEnemy(Buff(AURA_PERIODIC_HEAL)) == Tier::Heavy, "heal over time 139 on an enemy is the heavy tier");
    Check(onEnemy(Buff(AURA_MOD_DAMAGE_PERCENT_TAKEN)) == Tier::Heavy, "less damage taken is the heavy tier");
    for (std::uint32_t const aura :
         {AURA_MOD_INCREASE_SPEED, AURA_MOD_SPEED_ALWAYS, AURA_MOD_SPEED_NOT_STACK, AURA_MOD_MELEE_HASTE,
          AURA_MOD_RANGED_HASTE, AURA_MOD_CASTING_SPEED_NOT_STACK, AURA_HASTE_SPELLS, AURA_MOD_DAMAGE_PERCENT_DONE})
        Check(onEnemy(Buff(aura)) == Tier::Hinder,
              "speed, haste or damage done " + std::to_string(aura) + " is Hinder");
    Check(onEnemy(Buff(AURA_MOD_STAT)) == Tier::Rest, "stat buff 1459 on an enemy is Rest");
    AuraFacts shieldHaste = Buff(AURA_MOD_MELEE_HASTE);
    shieldHaste.effects[1] = EffectFacts{AURA_SCHOOL_ABSORB, 0, 0};
    Check(onEnemy(shieldHaste) == Tier::Heavy, "an enemy buff's worst effect decides");
    Check(onEnemy(Buff(AURA_MOD_STUN)) == Tier::Rest, "the friend's table is not the enemy's");
}

// CF.277 (3), CF.280: what is no candidate
void CandidateChecks()
{
    Check(AuraTier(Buff(AURA_MOD_STUN), Friend(), MAGIC, 0, true) == Tier::None, "a friend's positive aura: none");
    Check(AuraTier(Aura(AURA_MOD_STUN), Enemy(), MAGIC, 0, true) == Tier::None, "an enemy's negative aura: none");

    AuraFacts area = Aura(AURA_MOD_STUN);
    area.owned = false;
    Check(AuraTier(area, Friend(), MAGIC, 0, true) == Tier::None, "an area application the unit does not own: none");
    AuraFacts areaBuff = Buff(AURA_SCHOOL_IMMUNITY);
    areaBuff.owned = false;
    Check(AuraTier(areaBuff, Enemy(), MAGIC, 0, true) == Tier::None, "an enemy's area buff from another: none");

    AuraFacts banish = Aura(AURA_MOD_STUN);
    banish.spellMechanic = MECHANIC_BANISH;
    Check(AuraTier(banish, Friend(), MAGIC, 0, true) == Tier::None, "banish 710: none");

    UnitFacts blocked = Friend();
    blocked.diseaseBlocked = true;
    AuraFacts const plague = Dot(AURA_PERIODIC_LEECH, 400, 5);
    Check(AuraTier(plague, blocked, DISEASE, 0, true) == Tier::None, "2944 under aura 50536: none");
    Check(AuraTier(plague, blocked, MAGIC, 0, true) == Tier::Heavy, "the block stops diseases only");

    // CF.280 (2): the bot's own slow while a Free row that frees it is ready
    AuraFacts const slow = Aura(AURA_MOD_DECREASE_SPEED, LONG_MS, SNARE_BIT);
    AuraFacts const root = Aura(AURA_MOD_ROOT, LONG_MS, ROOT_BIT);
    Check(AuraTier(slow, Friend(true), MAGIC, SNARE_BIT, true) == Tier::None,
          "slow 120 on the bot with a ready snare-freeing tool: none");
    Check(AuraTier(slow, Friend(true), MAGIC, 0, true) == Tier::Hinder, "the tool on cooldown: Hinder");
    Check(AuraTier(slow, Friend(true), MAGIC, ROOT_BIT | STUN_BIT, true) == Tier::Hinder,
          "a tool that frees no snare leaves the slow");
    Check(AuraTier(root, Friend(true), MAGIC, ROOT_BIT, true) == Tier::None, "the own root a ready tool frees: none");
    Check(AuraTier(slow, Friend(false), MAGIC, SNARE_BIT, true) == Tier::Hinder,
          "another's slow: the bot cannot read another's tools");
    AuraFacts stunSnare = Aura(AURA_MOD_STUN, LONG_MS, SNARE_BIT | STUN_BIT);
    Check(AuraTier(stunSnare, Friend(true), MAGIC, SNARE_BIT | STUN_BIT, true) == Tier::Control,
          "a Control aura is not left to the tool");

    Check(BelowFloor(500, 700) && !BelowFloor(700, 700) && !BelowFloor(-1, 700) && !BelowFloor(0, 700) &&
              !BelowFloor(500, 0),
          "the duration floor: an ending aura under it; one without an end, or no floor, never");
}

// KC.265 (was CF.283 (2)): the lowest tier only with no mana or above the line, 40 % here; KC.266: it waits while the
// patient is critical
void ManaChecks()
{
    constexpr float LINE = 40.0f;
    Check(RestAllowed(true, 41.0f, LINE) && !RestAllowed(true, 40.0f, LINE) && RestAllowed(false, 0.0f, LINE),
          "Rest counts at 41 % mana, not at 40 %, always without mana");
    Check(Due(Tier::Rest, false) && !Due(Tier::Rest, true), "Rest is due but for a critical patient");
    Check(Due(Tier::Control, true) && Due(Tier::Heavy, true) && Due(Tier::Hinder, true),
          "a critical patient holds back no other tier");
    Check(!Due(Tier::None, false) && !Due(Tier::None, true), "no pick is never due");
    AuraFacts const weakness = Aura(AURA_MOD_DAMAGE_DONE);
    Check(AuraTier(weakness, Friend(), CURSE, 0, RestAllowed(true, 41.0f, LINE)) == Tier::Rest &&
              AuraTier(weakness, Friend(), CURSE, 0, RestAllowed(true, 40.0f, LINE)) == Tier::None,
          "curse 702 counted at 41 %, not at 40 %");
    Check(AuraTier(Aura(AURA_MOD_STUN), Friend(), MAGIC, 0, false) == Tier::Control &&
              AuraTier(Dot(AURA_PERIODIC_DAMAGE, 250, 8), Friend(), MAGIC, 0, false) == Tier::Heavy &&
              AuraTier(Aura(AURA_MOD_SILENCE), Friend(), MAGIC, 0, false) == Tier::Hinder,
          "the other tiers count at any mana");

    std::array<AuraFacts, 3> const auras{weakness, Aura(AURA_MOD_SILENCE), Aura(AURA_MOD_STUN, 1000)};
    Check(WorstTier(auras, Friend(), MAGIC, 0, true) == Tier::Hinder, "a unit's worst counted aura");
    std::array<AuraFacts, 2> const restOnly{weakness, Aura(AURA_MOD_STUN, 1000)};
    Check(WorstTier(restOnly, Friend(), MAGIC, 0, false) == Tier::None, "only Rest auras, no mana for them: none");
    Check(WorstTier(std::span<AuraFacts const>(), Friend(), MAGIC, 0, true) == Tier::None, "no aura: none");
}

// CF.277 (1), CF.278 (3): the rank and a row's lead
void RankChecks()
{
    Rank const healer{Tier::Hinder, Role::Healer, false, 3};
    Rank const tank{Tier::Hinder, Role::Tank, false, 0};
    Rank const other{Tier::Hinder, Role::Other, false, 1};
    Rank const pet{Tier::Hinder, Role::Pet, false, 0};
    Rank const masterOther{Tier::Hinder, Role::Other, true, 5};
    Rank const stunned{Tier::Control, Role::Pet, false, 9};
    Rank const none{};

    Check(Before(stunned, healer), "the worse effect first, whatever the role");
    Check(Before(healer, tank) && Before(tank, other) && Before(other, pet), "then healer, tank, others, pets");
    Check(Before(healer, masterOther) && Before(masterOther, other),
          "the master first within its role, not before a better role");
    Check(Before(Rank{Tier::Hinder, Role::Other, false, 1}, Rank{Tier::Hinder, Role::Other, false, 2}) &&
              !Before(Rank{Tier::Hinder, Role::Other, false, 2}, Rank{Tier::Hinder, Role::Other, false, 1}),
          "then the walk");
    Rank const due{Tier::Rest, Role::Pet, false, 9, true};
    Rank const dueHealer{Tier::Hinder, Role::Healer, false, 3, true};
    Check(Before(due, stunned) && !Before(stunned, due) && Before(dueHealer, due),
          "an answer that is due before a worse effect that is not, else as before");
    Check(!Before(Rank{Tier::None, Role::Healer, true, 0, true}, pet), "nothing to dispel is no pick, due or not");
    Check(!Before(tank, tank), "a rank is not before itself");
    Check(Before(pet, none) && !Before(none, pet) && !Before(none, none), "no pick ranks last");
    Check(Unbeatable(Rank{Tier::Control, Role::Healer, true, 4}) &&
              !Unbeatable(Rank{Tier::Control, Role::Healer, false, 0}) &&
              !Unbeatable(Rank{Tier::Heavy, Role::Healer, true, 0}),
          "the master healer under a control: nothing ranks before it");

    std::array<Rank, 2> const siblings{other, pet};
    Check(Leads(tank, siblings), "a row whose pick ranks first leads");
    std::array<Rank, 2> const worse{other, stunned};
    Check(!Leads(tank, worse), "a sibling's worse effect: the row yields");
    std::array<Rank, 1> const tie{tank};
    Check(Leads(tank, tie), "a tie does not yield: the table's order runs the earlier row first");
    std::array<Rank, 1> const empty{none};
    Check(Leads(tank, empty) && Leads(tank, std::span<Rank const>()), "a sibling without a pick never leads");
}

// CF.281 (1): what a dispel removes, by every effect
void RemovesChecks()
{
    SpellEffects cleanse{};
    cleanse[0] = SpellEffect{EFFECT_DISPEL, DISPEL_TYPE_POISON};
    cleanse[1] = SpellEffect{EFFECT_DISPEL, DISPEL_TYPE_DISEASE};
    cleanse[2] = SpellEffect{EFFECT_DISPEL, DISPEL_TYPE_MAGIC};
    Check(RemovesType(cleanse, POISON) && RemovesType(cleanse, DISEASE) && RemovesType(cleanse, MAGIC),
          "a Cleanse-like spell removes all three of its types, the first effect's and the others'");
    Check(!RemovesType(cleanse, CURSE), "nor a type it has no effect for");
    SpellEffects removeCurse{};
    removeCurse[0] = SpellEffect{EFFECT_DISPEL, DISPEL_TYPE_CURSE};
    Check(RemovesType(removeCurse, CURSE) && !RemovesType(removeCurse, MAGIC), "a one-type spell removes its type");
    SpellEffects steal{};
    steal[0] = SpellEffect{EFFECT_STEAL_BENEFICIAL_BUFF, DISPEL_TYPE_MAGIC};
    Check(RemovesType(steal, MAGIC), "a steal removes its type");
    SpellEffects other{};
    other[0] = SpellEffect{EFFECT_HEAL, DISPEL_TYPE_MAGIC};
    Check(!RemovesType(other, MAGIC), "another effect with the same number removes nothing");
}

// VG23: against players
void PlayerChecks()
{
    auto const on = [](AuraFacts aura, UnitFacts unit, bool back = false)
    {
        aura.byPlayer = true;
        aura.cameBack = back;
        return AuraTier(aura, unit, MAGIC, 0, true);
    };
    auto const buff = [](std::uint32_t aura, std::int32_t amount, std::uint32_t ticks = 0)
    {
        AuraFacts facts = Buff(aura);
        facts.effects[0] = EffectFacts{aura, amount, ticks};
        return facts;
    };
    UnitFacts paused = Friend();
    paused.pause = true;
    UnitFacts pausedEnemy = Enemy();
    pausedEnemy.pause = true;

    Check(on(Aura(AURA_MOD_STUN), Friend(), true) == Tier::Control && on(Aura(AURA_MOD_STUN), paused) == Tier::Control,
          "a lost control is always worth the cast, put back or in the pause");
    Check(on(Buff(AURA_SCHOOL_IMMUNITY), pausedEnemy, true) == Tier::Control, "so is an enemy's immunity");
    Check(on(Aura(AURA_MOD_DAMAGE_DONE), Friend()) == Tier::None,
          "the lowest tier is not worth a cast against players");
    Check(on(Buff(AURA_MOD_STAT), Enemy()) == Tier::None, "nor an enemy's stat buff");
    Check(on(Dot(AURA_PERIODIC_DAMAGE, 250, 8), Friend()) == Tier::Heavy, "heavy damage over time is");
    Check(on(Dot(AURA_PERIODIC_DAMAGE, 250, 8), Friend(), true) == Tier::None, "but not when it was just put back");
    Check(on(Aura(AURA_MOD_ROOT), Friend()) == Tier::Hinder && on(Aura(AURA_MOD_ROOT), paused) == Tier::None,
          "a root is, but not in the pause");
    UnitFacts cleaned = Friend();
    cleaned.cleaned = true;
    Check(on(Dot(AURA_PERIODIC_DAMAGE, 250, 8), cleaned) == Tier::None &&
              on(Aura(AURA_MOD_STUN), cleaned) == Tier::Control,
          "what an effect on the unit takes off anyway needs no cast, but for a lost control");

    Check(on(buff(AURA_PERIODIC_HEAL, 250, 4), Enemy()) == Tier::Heavy, "a heal with 10 % left on an enemy");
    Check(on(buff(AURA_PERIODIC_HEAL, 249, 4), Enemy()) == Tier::None, "less than 10 % is left to it");
    Check(on(buff(AURA_SCHOOL_ABSORB, 1000), Enemy()) == Tier::Heavy, "a shield of 10 %");
    Check(on(buff(AURA_SCHOOL_ABSORB, 999), Enemy()) == Tier::None, "a smaller one stays");
    Check(on(buff(AURA_MOD_DAMAGE_PERCENT_TAKEN, -20), Enemy()) == Tier::Heavy, "less damage taken");
    Check(on(buff(AURA_MOD_DAMAGE_PERCENT_TAKEN, 20), Enemy()) == Tier::None, "more damage taken stays on it");
    Check(on(buff(AURA_HASTE_SPELLS, 20), Enemy()) == Tier::Hinder, "a big haste");
    Check(on(buff(AURA_HASTE_SPELLS, 5), Enemy()) == Tier::None, "a small one stays");
    Check(on(buff(AURA_MOD_INCREASE_SPEED, 70), Enemy()) == Tier::None, "speed alone stays");

    // Without a player nothing changed: every aura here counts as before
    for (AuraFacts const& aura :
         {buff(AURA_PERIODIC_HEAL, 1, 1), buff(AURA_MOD_INCREASE_SPEED, 5), Buff(AURA_MOD_STAT)})
        Check(AuraTier(aura, pausedEnemy, MAGIC, 0, true) == EnemyTierOf(aura), "a creature's buff counts as before");
    Check(AuraTier(Aura(AURA_MOD_DAMAGE_DONE), paused, MAGIC, 0, true) == Tier::Rest,
          "a creature's debuff counts as before");

    Removed removed;
    Check(!removed.Pauses(5000) && !removed.CameBack(1, 139, 100, 5000), "no dispel yet: no pause, nothing came back");
    removed.Cast(5000);
    removed.Note(1, 139, 5000);
    Check(removed.Pauses(5000 + PAUSE_MS - 1) && !removed.Pauses(5000 + PAUSE_MS), "the pause ends");
    Check(removed.CameBack(1, 139, 1500, 7000), "an effect younger than the cast came back");
    Check(!removed.CameBack(1, 139, 2500, 7000), "an older one was not taken: it may be dispelled now");
    Check(!removed.CameBack(2, 139, 1500, 7000) && !removed.CameBack(1, 774, 1500, 7000),
          "another unit or effect did not");
    Check(!removed.CameBack(1, 139, 1500, 5000 + RETURN_MS), "after a while it counts again");
    removed.Note(1, 139, 8000);
    Check(!removed.CameBack(1, 139, 1500, 9000) && removed.CameBack(1, 139, 500, 9000),
          "a later cast counts from then");
    for (std::uint32_t spell = 1; spell <= 16; ++spell)
        removed.Note(3, 1000 + spell, 9000);
    Check(!removed.CameBack(1, 139, 100, 9500), "the oldest is forgotten first");
    Check(removed.CameBack(3, 1001, 100, 9500), "the newer ones are kept");
    Removed wrapped;
    wrapped.Cast(0xFFFFFF00u);
    wrapped.Note(1, 139, 0xFFFFFF00u);
    Check(wrapped.Pauses(100) && wrapped.CameBack(1, 139, 50, 200), "the clock may wrap");

    Removed marks;
    Check(!marks.MarkWaitsFor(53338, 1000), "a mark never set is set");
    marks.NoteMark(7, 53338, 1000);
    Check(marks.MarkWaitsFor(53338, 1500) == 7 && !marks.MarkWaitsFor(53338, 1000 + MARK_WAIT_MS),
          "a mark set a moment ago waits, not for ever");
    marks.NoteMark(8, 53338, 1200);
    Check(marks.MarkWaitsFor(53338, 1500) == 8, "the last enemy counts");
    Check(!marks.MarkWaitsFor(47865, 1500), "another mark does not wait");
    Check(!marks.Pauses(1500) && !marks.CameBack(7, 53338, 100, 1500), "a mark is no dispel");

    // The auras of the spells as the client's data has them
    Check(IsMark({68, 127, 0}), "Hunter's Mark");
    Check(IsMark({22, 87, 0}), "Curse of the Elements");
    Check(!IsMark({64, 0, 0}), "Viper Sting is no mark");
    Check(!IsMark({54, 0, 0}), "nor Scorpid Sting");
    Check(!IsMark({216, 75, 0}), "nor Curse of Tongues");
    Check(!IsMark({99, 101, 0}), "nor Curse of Weakness");
    Check(!IsMark({101, 0, 186}), "nor Faerie Fire");
    Check(!IsMark({4, 0, 0}) && !IsMark({3, 0, 0}) && !IsMark({0, 0, 0}), "nor a dummy, damage or nothing");

    auto const debuff = [](std::uint32_t aura, std::int32_t amount)
    {
        AuraFacts facts = Aura(aura);
        facts.effects[0] = EffectFacts{aura, amount, 0};
        return facts;
    };
    for (AuraFacts const& aura : {debuff(118, -50), debuff(AURA_HASTE_SPELLS, -30), debuff(64, 100)})
    {
        Check(on(aura, Friend()) == Tier::Hinder, "less healing, slower casts and a mana drain are worth a cast");
        Check(AuraTier(aura, Friend(), MAGIC, 0, true) == Tier::Rest, "a creature's count as before");
    }
    Check(on(buff(AURA_PERIODIC_ENERGIZE, 225), Enemy()) == Tier::Hinder, "an enemy's Innervate");
}

void OddsChecks()
{
    auto const of = [](std::uint32_t all, std::initializer_list<Tier> wanted, bool byPlayer = true)
    {
        Odds odds;
        odds.all = all;
        for (Tier const tier : wanted)
            odds.Want(tier, byPlayer);
        return odds;
    };
    auto const pays = [](Odds const& odds, Tier worst, std::uint32_t takes)
    { return Pays(worst, odds.ofPlayers, odds.Value(takes)); };

    Check(pays(of(1, {Tier::Hinder}), Tier::Hinder, 1), "one slow alone pays");
    Check(!pays(of(2, {Tier::Hinder}), Tier::Hinder, 1), "a slow beside something else does not pay for one effect");
    Check(pays(of(2, {Tier::Hinder}), Tier::Hinder, 2), "it does for a dispel that takes two");
    Check(pays(of(2, {Tier::Heavy}), Tier::Heavy, 1), "a heavy effect among two pays");
    Check(!pays(of(5, {Tier::Heavy}), Tier::Heavy, 1), "a heavy effect among five does not");
    Check(pays(of(5, {Tier::Heavy, Tier::Heavy, Tier::Hinder}), Tier::Heavy, 1), "three that matter among five do");
    Check(pays(of(30, {Tier::Control}), Tier::Control, 1), "a lost control is always worth the try");
    Check(pays(of(30, {Tier::Hinder}, false), Tier::Hinder, 1), "a creature's effect keeps the tier alone");
    Check(pays(of(3, {}), Tier::None, 1), "nothing wanted: the tier says so already");
    Check(Pays(Tier::Hinder, true, of(2, {Tier::Hinder}).Value(1) + of(2, {Tier::Hinder}).Value(1)),
          "half a chance at two types together pays");

    Tier const kinds[] = {Tier::Control, Tier::Heavy, Tier::Hinder, Tier::Rest};
    for (std::uint32_t all = 1; all <= 8; ++all)
        for (std::uint32_t takes = 1; takes <= 3; ++takes)
            for (Tier const tier : kinds)
            {
                Odds const one = of(all, {tier});
                Odds more = one;
                ++more.all;
                Check(more.Value(takes) <= one.Value(takes), "one more effect of no worth never raises the value");
                more.Want(Tier::Heavy, true);
                Check(more.Value(takes) >= of(all + 1, {tier}).Value(takes), "a wanted one never lowers it");
                Check(one.Value(takes + 1) >= one.Value(takes), "a dispel that takes more is never worth less");
                if (takes >= all)
                    Check(one.Value(takes) == WorthOf(tier), "one that takes all is worth all of it");
            }
}
}  // namespace

int main()
{
    OddsChecks();
    TierChecks();
    CandidateChecks();
    ManaChecks();
    RankChecks();
    RemovesChecks();
    PlayerChecks();

    std::cout << "dispel-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
