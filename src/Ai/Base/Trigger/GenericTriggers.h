/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_GENERICTRIGGERS_H
#define PLAYERBOTS_GENERICTRIGGERS_H

#include "HealthTriggers.h"
#include "KnownTimes.h"
#include "LifeRules.h"
#include "Player.h"
#include "RangeTriggers.h"
#include "Trigger.h"
#include <utility>

class PlayerbotAI;
class Unit;

class StatAvailable : public Trigger
{
public:
    StatAvailable(PlayerbotAI* botAI, int32 amount, std::string const name = "stat available")
        : Trigger(botAI, name), amount(amount) {}

protected:
    int32 amount;
};

class HighManaTrigger : public Trigger
{
public:
    HighManaTrigger(PlayerbotAI* botAI) : Trigger(botAI, "high mana") {}

    bool IsActive() override;
};

class EnoughManaTrigger : public Trigger
{
public:
    EnoughManaTrigger(PlayerbotAI* botAI) : Trigger(botAI, "enough mana") {}

    bool IsActive() override;
};

class AlmostFullManaTrigger : public Trigger
{
public:
    AlmostFullManaTrigger(PlayerbotAI* botAI) : Trigger(botAI, "almost full mana") {}

    bool IsActive() override;
};

class RageAvailable : public StatAvailable
{
public:
    RageAvailable(PlayerbotAI* botAI, int32 amount) : StatAvailable(botAI, amount, "rage available") {}

    bool IsActive() override;
};

class LightRageAvailableTrigger : public RageAvailable
{
public:
    LightRageAvailableTrigger(PlayerbotAI* botAI) : RageAvailable(botAI, 20) {}
};

class MediumRageAvailableTrigger : public RageAvailable
{
public:
    MediumRageAvailableTrigger(PlayerbotAI* botAI) : RageAvailable(botAI, 40) {}
};

class HighRageAvailableTrigger : public RageAvailable
{
public:
    HighRageAvailableTrigger(PlayerbotAI* botAI) : RageAvailable(botAI, 60) {}
};

class EnergyAvailable : public StatAvailable
{
public:
    EnergyAvailable(PlayerbotAI* botAI, int32 amount) : StatAvailable(botAI, amount, "energy available") {}

    bool IsActive() override;
};

class LightEnergyAvailableTrigger : public EnergyAvailable
{
public:
    LightEnergyAvailableTrigger(PlayerbotAI* botAI) : EnergyAvailable(botAI, 20) {}
};

class MediumEnergyAvailableTrigger : public EnergyAvailable
{
public:
    MediumEnergyAvailableTrigger(PlayerbotAI* botAI) : EnergyAvailable(botAI, 40) {}
};

class HighEnergyAvailableTrigger : public EnergyAvailable
{
public:
    HighEnergyAvailableTrigger(PlayerbotAI* botAI) : EnergyAvailable(botAI, 60) {}
};

class ComboPointsAvailableTrigger : public StatAvailable
{
public:
    ComboPointsAvailableTrigger(PlayerbotAI* botAI, int32 amount = 5)
        : StatAvailable(botAI, amount, "combo points available")
    {
    }

    bool IsActive() override;
};

class ComboPointsNotFullTrigger : public StatAvailable
{
public:
    ComboPointsNotFullTrigger(PlayerbotAI* botAI, int32 amount = 5, std::string const name = "combo points not full")
        : StatAvailable(botAI, amount, name)
    {
    }

    bool IsActive() override;
};

class LoseAggroTrigger : public Trigger
{
public:
    LoseAggroTrigger(PlayerbotAI* botAI) : Trigger(botAI, "lose aggro") {}

    bool IsActive() override;
};

class HasAggroTrigger : public Trigger
{
public:
    HasAggroTrigger(PlayerbotAI* botAI) : Trigger(botAI, "have aggro") {}

    bool IsActive() override;
};

class SpellTrigger : public Trigger
{
public:
    SpellTrigger(PlayerbotAI* botAI, std::string const spell, int32 checkInterval = 1)
        : Trigger(botAI, spell, checkInterval), spell(spell)
    {
    }

    std::string const GetTargetName() override { return "current target"; }
    std::string const& getName() override { return spell; }
    bool IsActive() override;

protected:
    std::string spell;
};

class SpellCanBeCastTrigger : public SpellTrigger
{
public:
    SpellCanBeCastTrigger(PlayerbotAI* botAI, std::string const spell) : SpellTrigger(botAI, spell) {}

    bool IsActive() override;
};

class SpellNoCooldownTrigger : public SpellTrigger
{
public:
    SpellNoCooldownTrigger(PlayerbotAI* botAI, std::string const spell) : SpellTrigger(botAI, spell) {}

    bool IsActive() override;
};

class SpellCooldownTrigger : public SpellTrigger
{
public:
    SpellCooldownTrigger(PlayerbotAI* botAI, std::string const spell) : SpellTrigger(botAI, spell) {}

    std::string const GetTargetName() override { return "self target"; }
    bool IsActive() override;
};

class InterruptSpellTrigger : public SpellTrigger
{
public:
    InterruptSpellTrigger(PlayerbotAI* botAI, std::string const spell) : SpellTrigger(botAI, spell) {}

    bool IsActive() override;
};

class DeflectSpellTrigger : public SpellTrigger
{
public:
    DeflectSpellTrigger(PlayerbotAI* botAI, std::string const spell) : SpellTrigger(botAI, spell) {}

    bool IsActive() override;
};

class AttackerCountTrigger : public Trigger
{
public:
    AttackerCountTrigger(PlayerbotAI* botAI, int32 amount, float distance = sPlayerbotAIConfig.SightDistance)
        : Trigger(botAI), amount(amount), distance(distance) {}

    bool IsActive() override;
    std::string const& getName() override
    {
        static std::string const value("attacker count");
        return value;
    }

protected:
    int32 amount;
    float distance;
};

class HasAttackersTrigger : public AttackerCountTrigger
{
public:
    HasAttackersTrigger(PlayerbotAI* botAI) : AttackerCountTrigger(botAI, 1) {}
};

class MyAttackerCountTrigger : public AttackerCountTrigger
{
public:
    MyAttackerCountTrigger(PlayerbotAI* botAI, int32 amount) : AttackerCountTrigger(botAI, amount) {}

    bool IsActive() override;
    std::string const& getName() override
    {
        static std::string const value("my attacker count");
        return value;
    }
};

class BeingAttackedTrigger : public MyAttackerCountTrigger
{
public:
    BeingAttackedTrigger(PlayerbotAI* botAI) : MyAttackerCountTrigger(botAI, 1) {}
    std::string const& getName() override
    {
        static std::string const value("being attacked");
        return value;
    }
};

class AoeTrigger : public AttackerCountTrigger
{
public:
    AoeTrigger(PlayerbotAI* botAI, int32 amount = 3, float range = 15.0f)
        : AttackerCountTrigger(botAI, amount), range(range) {}

    bool IsActive() override;
    std::string const& getName() override
    {
        static std::string const value("aoe");
        return value;
    }

private:
    float range;
};

class NoFoodTrigger : public Trigger
{
public:
    NoFoodTrigger(PlayerbotAI* botAI) : Trigger(botAI, "no food trigger", 10) {}

    bool IsActive() override;
};

class NoDrinkTrigger : public Trigger
{
public:
    NoDrinkTrigger(PlayerbotAI* botAI) : Trigger(botAI, "no drink trigger", 10) {}

    bool IsActive() override;
};

class LightAoeTrigger : public AoeTrigger
{
public:
    LightAoeTrigger(PlayerbotAI* botAI) : AoeTrigger(botAI, 2, 8.0f) {}
};

class MediumAoeTrigger : public AoeTrigger
{
public:
    MediumAoeTrigger(PlayerbotAI* botAI) : AoeTrigger(botAI, 3, 8.0f) {}
};

class HighAoeTrigger : public AoeTrigger
{
public:
    HighAoeTrigger(PlayerbotAI* botAI) : AoeTrigger(botAI, 4, 8.0f) {}
};

class BuffTrigger : public SpellTrigger
{
public:
    BuffTrigger(PlayerbotAI* botAI, std::string const spell, int32 checkInterval = 1,
        bool checkIsOwner = false, bool checkDuration = false, uint32 beforeDuration = 0)
        : SpellTrigger(botAI, spell, checkInterval)
    {
        this->checkIsOwner = checkIsOwner;
        this->checkDuration = checkDuration;
        this->beforeDuration = beforeDuration;
    }

public:
    std::string const GetTargetName() override { return "self target"; }
    bool IsBuffTrigger() override { return true; }
    bool IsActive() override;

protected:
    bool checkIsOwner;
    bool checkDuration;
    uint32 beforeDuration;
};

class BuffOnPartyTrigger : public BuffTrigger
{
public:
    BuffOnPartyTrigger(PlayerbotAI* botAI, std::string const spell, int32 checkInterval = 1)
        : BuffTrigger(botAI, spell, checkInterval) {}

    Value<Unit*>* GetTargetValue() override;
    bool IsActive() override;
    std::string const& getName() override
    {
        nameCache = spell + " on party";
        return nameCache;
    }

private:
    std::string nameCache;
};

class NoAttackersTrigger : public Trigger
{
public:
    NoAttackersTrigger(PlayerbotAI* botAI) : Trigger(botAI, "no attackers") {}

    bool IsActive() override;
};

class NoTargetTrigger : public Trigger
{
public:
    NoTargetTrigger(PlayerbotAI* botAI) : Trigger(botAI, "no target") {}

    bool IsActive() override;
};

class InvalidTargetTrigger : public Trigger
{
public:
    InvalidTargetTrigger(PlayerbotAI* botAI) : Trigger(botAI, "invalid target") {}

    bool IsActive() override;
};

class TargetInSightTrigger : public Trigger
{
public:
    TargetInSightTrigger(PlayerbotAI* botAI) : Trigger(botAI, "target in sight") {}

    bool IsActive() override;
};

class DebuffTrigger : public BuffTrigger
{
public:
    DebuffTrigger(PlayerbotAI* botAI, std::string const spell, int32 checkInterval = 1, bool checkIsOwner = false,
                  float needLifeTime = LifeRules::LASTING_SPELL_SECONDS, uint32 beforeDuration = 0)
        : BuffTrigger(botAI, spell, checkInterval, checkIsOwner, false, beforeDuration), needLifeTime(needLifeTime) {}

    std::string const GetTargetName() override { return "current target"; }
    bool IsDebuffTrigger() override { return true; }
    bool IsActive() override;

protected:
    float needLifeTime;
};

class DebuffOnBossTrigger : public DebuffTrigger
{
public:
    DebuffOnBossTrigger(PlayerbotAI* botAI, std::string const spell, int32 checkInterval = 1, bool checkIsOwner = false)
        : DebuffTrigger(botAI, spell, checkInterval, checkIsOwner) {}
    bool IsActive() override;
};

class DebuffOnAttackerTrigger : public DebuffTrigger
{
public:
    DebuffOnAttackerTrigger(PlayerbotAI* botAI, std::string const spell, bool checkIsOwner = true,
                            float needLifeTime = LifeRules::LASTING_SPELL_SECONDS)
        : DebuffTrigger(botAI, spell, 1, checkIsOwner, needLifeTime) {}

    Value<Unit*>* GetTargetValue() override;
    std::string const& getName() override
    {
        nameCache = spell + " on attacker";
        return nameCache;
    }

private:
    std::string nameCache;
};

class BoostTrigger : public BuffTrigger
{
public:
    BoostTrigger(PlayerbotAI* botAI, std::string const spell) : BuffTrigger(botAI, spell, 1) {}

    bool IsActive() override;

private:
    uint32 spellId = 0;  // the spell's id, looked up until the bot knows the spell
};

class HealerShouldAttackTrigger : public Trigger
{
public:
    HealerShouldAttackTrigger(PlayerbotAI* botAI)
        : Trigger(botAI, "healer should attack", 1) {}

    bool IsActive() override;
};

class RandomTrigger : public Trigger
{
public:
    RandomTrigger(PlayerbotAI* botAI, std::string const name, int32 probability = 7);

    bool IsActive() override;
    bool IsCheckedSeldom() const override { return true; }

protected:
    // The rolls' sides: 1 chance in this many
    int32 Sides() const;
    // LI27a: how often each chance trigger fires, by the bot's status (a counter only)
    void CountFired();

    int32 probability;
    uint32 lastCheck;
};

// LI27i: `often`, `very often`, `random` and `seldom`. Outside a fight and a battleground, whose looks stay, the habit
// draws the time of its next turn (BotEvents::HabitTurn), on average as often as the die gave it
class HabitTrigger : public RandomTrigger
{
public:
    // `wakes`: the bot looks at the turn's time. `very often` does not: its loot roll has its own event (LI27c), and
    // master fishing is a real player's bot, which keeps its looks
    HabitTrigger(PlayerbotAI* botAI, std::string const name, int32 probability, bool wakes = true)
        : RandomTrigger(botAI, name, probability), wakes(wakes) {}

    bool IsActive() override;

private:
    BotEvents::HabitTurn turn;
    bool wakes;
};

// `often`: a habit; a test's `often` constraint makes it fire at every check
class OftenTrigger : public HabitTrigger
{
public:
    OftenTrigger(PlayerbotAI* botAI) : HabitTrigger(botAI, "often", 5) {}

    bool IsActive() override;
};

// Logic cost LI27j: the scan for loot around the bot has a time of its own: every WAKE_MS, the mean of the old chance
// at a standing bot's looks. A look that comes anyway from RIDE_MS on takes the scan along
class LootScanTrigger : public Trigger
{
public:
    LootScanTrigger(PlayerbotAI* botAI) : Trigger(botAI, "loot scan") {}

    bool IsActive() override;
    bool IsCheckedSeldom() const override { return true; }

private:
    static constexpr uint32 RIDE_MS = 8000;
    static constexpr uint32 WAKE_MS = 10000;

    uint32 scannedMs = 0;  // 0: due at the next look
};

// A wanted thing came near enough and brought this check (WantedThings.h). The scans that wait for a chance or for the
// next second at other checks look at once: the thing asks for one look only. O(1)
class WantedInSightTrigger : public Trigger
{
public:
    WantedInSightTrigger(PlayerbotAI* botAI) : Trigger(botAI, "wanted in sight") {}

    bool IsActive() override;
};

class AndTrigger : public Trigger
{
public:
    AndTrigger(PlayerbotAI* botAI, Trigger* ls, Trigger* rs) : Trigger(botAI), ls(ls), rs(rs) {}
    virtual ~AndTrigger()
    {
        delete ls;
        delete rs;
    }

    bool IsActive() override;
    std::string const& getName() override;

protected:
    Trigger* ls;
    Trigger* rs;

private:
    std::string nameCache;
};

class TwoTriggers : public Trigger
{
public:
    explicit TwoTriggers(PlayerbotAI* botAI, std::string name1 = "", std::string name2 = "") : Trigger(botAI)
    {
        this->name1 = std::move(name1);
        this->name2 = std::move(name2);
    }
    bool IsActive() override;
    std::string const& getName() override;

protected:
    std::string name1;
    std::string name2;

private:
    std::string nameCache;
};

class SnareTargetTrigger : public DebuffTrigger
{
public:
    SnareTargetTrigger(PlayerbotAI* botAI, std::string const spell) : DebuffTrigger(botAI, spell) {}

    Value<Unit*>* GetTargetValue() override;
    std::string const& getName() override
    {
        nameCache = spell + " on snare target";
        return nameCache;
    }

private:
    std::string nameCache;
};

// A relieve tool's trigger (CF14d, CF.151 (4)): due when `relieve target` has a unit for the tool. The row's name
// stays the snare's (CF14c owns rows and tables)
class RelieveTargetTrigger : public Trigger
{
public:
    RelieveTargetTrigger(PlayerbotAI* botAI, std::string const spell)
        : Trigger(botAI, spell), spell(spell), rowName(spell + " on snare target")
    {
    }

    Value<Unit*>* GetTargetValue() override;
    bool IsActive() override;
    std::string const& getName() override { return rowName; }

protected:
    std::string const spell;
    // the name is fixed with the spell, so it is built once (logic cost LG11: names by reference)
    std::string const rowName;
};

class LowManaTrigger : public Trigger
{
public:
    LowManaTrigger(PlayerbotAI* botAI) : Trigger(botAI, "low mana") {}

    bool IsActive() override;
};

class MediumManaTrigger : public Trigger
{
public:
    MediumManaTrigger(PlayerbotAI* botAI) : Trigger(botAI, "medium mana") {}

    bool IsActive() override;
};

class LowEnergyTrigger : public Trigger
{
public:
    LowEnergyTrigger(PlayerbotAI* botAI, uint8 threshold = 30) : Trigger(botAI, "low energy"), threshold(threshold) {}

    bool IsActive() override;

private:
    uint8 threshold;
};

class NoPetTrigger : public Trigger
{
public:
    NoPetTrigger(PlayerbotAI* botAI) : Trigger(botAI, "no pet", 5 * IN_MILLISECONDS) {}

    virtual bool IsActive() override;
};

class HasPetTrigger : public Trigger
{
public:
    HasPetTrigger(PlayerbotAI* botAI) : Trigger(botAI, "has pet", 5 * IN_MILLISECONDS) {}

    virtual bool IsActive() override;
};

// CF.306: the pet, or a guardian of its kind, follows the bot's attack (PetRules::Orders), by one order per
// target (PetRules::SentOrder). Checked at most every 500 ms: only an order the core refuses repeats, and it takes no
// turn
class PetAttackTrigger : public Trigger
{
public:
    PetAttackTrigger(PlayerbotAI* botAI) : Trigger(botAI, "pet should attack", 500) {}

    virtual bool IsActive() override;
};

// awareness-5 AX7d2 (HoldFirstRules.h): the promised hold is still to come, and the bot stands where it can cast it
class HoldFirstTrigger : public Trigger
{
public:
    HoldFirstTrigger(PlayerbotAI* botAI) : Trigger(botAI, "hold first") {}

    bool IsActive() override;
};

// ... or it has to walk there first
class HoldOutOfReachTrigger : public Trigger
{
public:
    HoldOutOfReachTrigger(PlayerbotAI* botAI) : Trigger(botAI, "hold out of reach") {}

    bool IsActive() override;
};

// AX.4: the current target's fight did not begin (PlayerbotAI::ChosenNotBegun): the bot walks up and strikes
class ChosenNotBegunTrigger : public Trigger
{
public:
    static constexpr char const* NAME = "chosen not begun";

    ChosenNotBegunTrigger(PlayerbotAI* botAI) : Trigger(botAI, NAME) {}

    bool IsActive() override;
};

// CF.307 (3): the pet's autocast rule's inputs (PetRules::Inputs) differ from the ones last applied
class PetAutocastTrigger : public Trigger
{
public:
    PetAutocastTrigger(PlayerbotAI* botAI) : Trigger(botAI, "pet autocast", 1 * IN_MILLISECONDS) {}

    bool IsActive() override;
};

class ItemCountTrigger : public Trigger
{
public:
    ItemCountTrigger(PlayerbotAI* botAI, std::string const item, int32 count, int32 interval = 30 * IN_MILLISECONDS)
        : Trigger(botAI, item, interval), item(item), count(count) {}

    bool IsActive() override;
    std::string const& getName() override
    {
        static std::string const value("item count");
        return value;
    }

protected:
    std::string const item;
    int32 count;
};

class AmmoCountTrigger : public ItemCountTrigger
{
public:
    AmmoCountTrigger(PlayerbotAI* botAI, std::string const item, uint32 count = 1,
                     int32 interval = 30 * IN_MILLISECONDS)
        : ItemCountTrigger(botAI, item, count, interval) {}
    bool IsActive() override;
};

class HasAuraTrigger : public Trigger
{
public:
    HasAuraTrigger(PlayerbotAI* botAI, std::string const spell, int32 checkInterval = 1)
        : Trigger(botAI, spell, checkInterval) {}

    std::string const GetTargetName() override { return "self target"; }
    bool IsActive() override;
};

class HasAuraStackTrigger : public Trigger
{
public:
    HasAuraStackTrigger(PlayerbotAI* botAI, std::string spell, int stack, int checkInterval = 1)
        : Trigger(botAI, spell, checkInterval), stack(stack) {}

    std::string const GetTargetName() override { return "self target"; }
    bool IsActive() override;

private:
    int stack;
};

class HasNoAuraTrigger : public Trigger
{
public:
    HasNoAuraTrigger(PlayerbotAI* botAI, std::string const spell) : Trigger(botAI, spell) {}

    std::string const GetTargetName() override { return "self target"; }
    bool IsActive() override;
};

class TimerTrigger : public Trigger
{
public:
    TimerTrigger(PlayerbotAI* botAI) : Trigger(botAI, "timer"), lastCheck(0) {}

    bool IsActive() override;

private:
    time_t lastCheck;
};

class TimerBGTrigger : public Trigger
{
public:
    TimerBGTrigger(PlayerbotAI* botAI) : Trigger(botAI, "timer bg"), lastCheck(0) {}

    bool IsActive() override;

private:
    time_t lastCheck;
};

class TankAssistTrigger : public NoAttackersTrigger
{
public:
    TankAssistTrigger(PlayerbotAI* botAI) : NoAttackersTrigger(botAI) {}

    bool IsActive() override;
};

class IsBehindTargetTrigger : public Trigger
{
public:
    IsBehindTargetTrigger(PlayerbotAI* botAI) : Trigger(botAI, "behind target") {}

    bool IsActive() override;
};

class IsNotBehindTargetTrigger : public Trigger
{
public:
    IsNotBehindTargetTrigger(PlayerbotAI* botAI) : Trigger(botAI, "is not behind target") {}

    bool IsActive() override;
};

class CanGoBehindTargetTrigger : public Trigger
{
public:
    CanGoBehindTargetTrigger(PlayerbotAI* botAI) : Trigger(botAI, "can go behind target") {}

    bool IsActive() override;
};

class IsNotFacingTargetTrigger : public Trigger
{
public:
    IsNotFacingTargetTrigger(PlayerbotAI* botAI) : Trigger(botAI, "not facing target") {}

    bool IsActive() override;
};

class HasCcTargetTrigger : public Trigger
{
public:
    HasCcTargetTrigger(PlayerbotAI* botAI, std::string const name) : Trigger(botAI, name) {}

    bool IsActive() override;
};

class NoMovementTrigger : public Trigger
{
public:
    NoMovementTrigger(PlayerbotAI* botAI, std::string const name) : Trigger(botAI, name) {}

    bool IsActive() override;
};

class NoPossibleTargetsTrigger : public Trigger
{
public:
    NoPossibleTargetsTrigger(PlayerbotAI* botAI) : Trigger(botAI, "no possible targets") {}

    bool IsActive() override;
};

class NotDpsTargetActiveTrigger : public Trigger
{
public:
    NotDpsTargetActiveTrigger(PlayerbotAI* botAI) : Trigger(botAI, "not dps target active") {}

    bool IsActive() override;
};

class NotDpsAoeTargetActiveTrigger : public Trigger
{
public:
    NotDpsAoeTargetActiveTrigger(PlayerbotAI* botAI) : Trigger(botAI, "not dps aoe target active") {}

    bool IsActive() override;
};

class PossibleAddsTrigger : public Trigger
{
public:
    PossibleAddsTrigger(PlayerbotAI* botAI) : Trigger(botAI, "possible adds") {}

    bool IsActive() override;
};

class FearSleepSapTrigger : public Trigger
{
public:
    FearSleepSapTrigger(PlayerbotAI* botAI) : Trigger(botAI, "fear sleep sap", 1) {}

    bool IsActive() override;
};

class PoisonDiseaseBleedTrigger : public Trigger
{
public:
    PoisonDiseaseBleedTrigger(PlayerbotAI* botAI) : Trigger(botAI, "poison disease bleed", 1) {}

    bool IsActive() override;
};

class IsSwimmingTrigger : public Trigger
{
public:
    IsSwimmingTrigger(PlayerbotAI* botAI) : Trigger(botAI, "swimming") {}

    bool IsActive() override;
};

class HasItemForSpellTrigger : public Trigger
{
public:
    HasItemForSpellTrigger(PlayerbotAI* botAI, std::string const spell) : Trigger(botAI, spell) {}

    bool IsActive() override;
};

class TargetChangedTrigger : public Trigger
{
public:
    TargetChangedTrigger(PlayerbotAI* botAI) : Trigger(botAI, "target changed") {}

    bool IsActive() override;
};

class InterruptEnemyHealerTrigger : public SpellTrigger
{
public:
    InterruptEnemyHealerTrigger(PlayerbotAI* botAI, std::string const spell) : SpellTrigger(botAI, spell) {}

    Value<Unit*>* GetTargetValue() override;
    std::string const& getName() override
    {
        nameCache = spell + " on enemy healer";
        return nameCache;
    }

private:
    std::string nameCache;
};

class RandomBotUpdateTrigger : public RandomTrigger
{
public:
    RandomBotUpdateTrigger(PlayerbotAI* botAI) : RandomTrigger(botAI, "random bot update", 30 * 1000) {}

    bool IsActive() override;
};

class NoNonBotPlayersAroundTrigger : public Trigger
{
public:
    NoNonBotPlayersAroundTrigger(PlayerbotAI* botAI)
        : Trigger(botAI, "no non bot players around", 10 * IN_MILLISECONDS) {}

    bool IsActive() override;
};

class NewPlayerNearbyTrigger : public Trigger
{
public:
    NewPlayerNearbyTrigger(PlayerbotAI* botAI) : Trigger(botAI, "new player nearby", 10 * IN_MILLISECONDS) {}

    bool IsActive() override;
};

class CollisionTrigger : public Trigger
{
public:
    CollisionTrigger(PlayerbotAI* botAI) : Trigger(botAI, "collision", 5 * IN_MILLISECONDS) {}

    bool IsActive() override;
};

class StayTimeTrigger : public Trigger
{
public:
    StayTimeTrigger(PlayerbotAI* botAI, uint32 delay, std::string const name)
        : Trigger(botAI, name, 5 * IN_MILLISECONDS), delay(delay) {}

    bool IsActive() override;

private:
    uint32 delay;
};

class SitTrigger : public StayTimeTrigger
{
public:
    SitTrigger(PlayerbotAI* botAI) : StayTimeTrigger(botAI, sPlayerbotAIConfig.SitDelay, "sit") {}
};

class ReturnToStayPositionTrigger : public Trigger
{
public:
    ReturnToStayPositionTrigger(PlayerbotAI* botAI) : Trigger(botAI, "return to stay position", 2) {}

    virtual bool IsActive() override;
};

class ReturnTrigger : public StayTimeTrigger
{
public:
    ReturnTrigger(PlayerbotAI* botAI) : StayTimeTrigger(botAI, sPlayerbotAIConfig.ReturnDelay, "return") {}
};

class GiveItemTrigger : public Trigger
{
public:
    GiveItemTrigger(PlayerbotAI* botAI, std::string const name, std::string const value)
        : Trigger(botAI, name, 2 * IN_MILLISECONDS), value(value) {}

    bool IsActive() override;

protected:
    std::string const value;
};

class GiveFoodTrigger : public GiveItemTrigger
{
public:
    GiveFoodTrigger(PlayerbotAI* botAI) : GiveItemTrigger(botAI, "give food", "party member without food") {}
};

class GiveWaterTrigger : public GiveItemTrigger
{
public:
    GiveWaterTrigger(PlayerbotAI* botAI) : GiveItemTrigger(botAI, "give water", "party member without water") {}
};

class IsMountedTrigger : public Trigger
{
public:
    IsMountedTrigger(PlayerbotAI* botAI) : Trigger(botAI, "mounted", 1) {}

    bool IsActive() override;
};

class CorpseNearTrigger : public Trigger
{
public:
    CorpseNearTrigger(PlayerbotAI* botAI) : Trigger(botAI, "corpse near", 1 * IN_MILLISECONDS) {}

    bool IsActive() override;
};

// AW9, AS15: a bot recovers before it takes up its work (awareness INTERFACE.md §3.6, §19.5): sick, or its recovery
// after a rise or a flight's end runs. Constant time: the store's recovery, the sickness aura; it judges nothing
class RecoveringTrigger : public Trigger
{
public:
    RecoveringTrigger(PlayerbotAI* botAI) : Trigger(botAI, "recovering") {}

    bool IsActive() override;
};

// AW37b: the bot's held trip has a route that was not judged by the known danger yet (awareness INTERFACE.md §4.8).
// Constant time: the trip's two ids against the last judged pair
class WayDangerTrigger : public Trigger
{
public:
    WayDangerTrigger(PlayerbotAI* botAI) : Trigger(botAI, "way danger") {}

    bool IsActive() override;
};

// AW38b: a rise the leaving has not judged yet (awareness INTERFACE.md §3.6). Constant time: one flag of the store. Or
// the bot has a reason to give its place up because of a player (WorldPvp::PlaceDue, WP68)
class LeavingTrigger : public Trigger
{
public:
    LeavingTrigger(PlayerbotAI* botAI) : Trigger(botAI, "leaving") {}

    bool IsActive() override;
};

class IsFallingTrigger : public Trigger
{
public:
    IsFallingTrigger(PlayerbotAI* botAI) : Trigger(botAI, "falling", 10 * IN_MILLISECONDS) {}

    bool IsActive() override;
};

class IsFallingFarTrigger : public Trigger
{
public:
    IsFallingFarTrigger(PlayerbotAI* botAI) : Trigger(botAI, "falling far", 10 * IN_MILLISECONDS) {}

    bool IsActive() override;
};

class HasAreaDebuffTrigger : public Trigger
{
public:
    HasAreaDebuffTrigger(PlayerbotAI* botAI) : Trigger(botAI, "have area debuff") {}

    bool IsActive() override;
};

class BuffOnMainTankTrigger : public BuffTrigger
{
public:
    BuffOnMainTankTrigger(PlayerbotAI* botAI, std::string spell, bool checkIsOwner = false, int checkInterval = 1)
        : BuffTrigger(botAI, spell, checkInterval, checkIsOwner) {}

public:
    virtual Value<Unit*>* GetTargetValue();
};

class SelfResurrectTrigger : public Trigger
{
public:
    SelfResurrectTrigger(PlayerbotAI* botAI) : Trigger(botAI, "can self resurrect") {}

    // AW33b: a body only; a ghost keeps the field after it gave its self-resurrection up
    bool IsActive() override
    {
        return !bot->IsAlive() && !bot->HasPlayerFlag(PLAYER_FLAGS_GHOST) && bot->GetUInt32Value(PLAYER_SELF_RES_SPELL);
    }
};

class ResurrectPendingTrigger : public Trigger
{
public:
    ResurrectPendingTrigger(PlayerbotAI* botAI) : Trigger(botAI, "resurrect request pending") {}

    bool IsActive() override { return bot->isResurrectRequested(); }
};

class NewPetTrigger : public Trigger
{
public:
    NewPetTrigger(PlayerbotAI* botAI) : Trigger(botAI, "new pet"), lastPetGuid(ObjectGuid::Empty), triggered(false) {}

    bool IsActive() override;

private:
    ObjectGuid lastPetGuid;
    bool triggered;
};

class ForceRebuffPendingTrigger : public Trigger
{
public:
    ForceRebuffPendingTrigger(PlayerbotAI* botAI) : Trigger(botAI, "force rebuff pending") {}

    bool IsActive() override;
};

#endif
