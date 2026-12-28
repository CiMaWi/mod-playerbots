/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ShamanTriggers.h"

#include <algorithm>
#include <array>
#include <ctime>
#include <iterator>
#include <utility>

#include "BotMotion.h"
#include "Creature.h"
#include "EnemyPicture.h"
#include "InstanceScript.h"
#include "ItemTemplate.h"
#include "Live.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "ShamanActions.h"
#include "Timer.h"
#include "TotemRecallRules.h"
#include "TotemsShamanStrategy.h"
#include "Unit.h"

namespace
{
template <size_t N>
bool IsOneOf(uint32 const (&ids)[N], uint32 id)
{
    return std::find(std::begin(ids), std::end(ids), id) != std::end(ids);
}
}  // namespace

bool MainHandWeaponNoImbueTrigger::IsActive()
{
    Item* const itemForSpell = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
    if (!itemForSpell || itemForSpell->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT))
        return false;

    return true;
}

bool OffHandWeaponNoImbueTrigger::IsActive()
{
    Item* const itemForSpell = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND);
    if (!itemForSpell)
        return false;

    uint32 invType = itemForSpell->GetTemplate()->InventoryType;
    bool allowedType = (invType == INVTYPE_WEAPON) || (invType == INVTYPE_WEAPONOFFHAND);
    if (itemForSpell->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT) || !allowedType)
        return false;

    return true;
}

// Checks if the target's health is above 25%/1500 hp. Returns false if either are true.
// This logic exists to prevent the use of Earth Shock on bosses as an Elemental Shaman.
bool EarthShockExecuteTrigger::IsActive()
{
    Unit* target = AI_VALUE(Unit*, "current target");
    if (!target)
        return false;

    float percent = 100.0f * target->GetHealth() / target->GetMaxHealth();
    if (percent >= 25.0f)
        return false;

    if (target->GetHealth() >= 1500)
        return false;

    return true;
}

bool TotemTrigger::IsActive()
{
    return AI_VALUE(uint8, "attacker count") >= attackerCount &&
        !AI_VALUE2(bool, "has totem", name) &&
        !botAI->HasAura(name, bot);
}

bool WaterWalkingTrigger::IsActive()
{
    return BuffTrigger::IsActive() && AI_VALUE2(bool, "swimming", "self target");
}

bool WaterBreathingTrigger::IsActive()
{
    return BuffTrigger::IsActive() && BotMotion::WantsBreathing(*botAI, AI_VALUE2(bool, "swimming", "self target"));
}

bool WaterWalkingOnPartyTrigger::IsActive()
{
    return BuffOnPartyTrigger::IsActive() && AI_VALUE2(bool, "swimming", "self target");
}

bool WaterBreathingOnPartyTrigger::IsActive()
{
    return BuffOnPartyTrigger::IsActive() && BotMotion::WantsBreathing(*botAI, AI_VALUE2(bool, "swimming", "self target"));
}

// Checks if Chain Lightning is on Cooldown, and prevents activation if it is.
// This is to ensure that Elemental Mastery is used on Lava Burst (2.0 second cast),
// and not on Chain Lightning (1.5 second cast with talents).
bool ElementalMasteryTrigger::IsActive()
{
    return bot->GetSpellHistory()->HasCooldown(421);
}

// Checks if Sprit Wolves are out/if Spirit Walk buff is not on the bot/if the cooldown for Spirit Walk is ready.
// There is custom code for the Spirit Walk cooldown (32 seconds), since no working
// code exists in the AC/Playerbots repo for checking if a guardian's spell is on cooldown.
bool SpiritWalkTrigger::IsActive()
{
    constexpr uint32 SPIRIT_WOLF = 29264u;
    constexpr uint32 SPIRIT_WALK_SPELL_ID = 58875u;
    constexpr int COOLDOWN_IN_SECONDS = 32;

    time_t now = GetEpochTime().count();

    if ((now - lastSpiritWalkTime) < COOLDOWN_IN_SECONDS)
        return false;

    for (Unit* unit : bot->m_Controlled)
    {
        Creature* wolf = dynamic_cast<Creature*>(unit);
        if (wolf && wolf->GetEntry() == SPIRIT_WOLF && wolf->IsAlive())
        {
            if (!bot->HasAura(SPIRIT_WALK_SPELL_ID))
            {
                lastSpiritWalkTime = now;
                return true;
            }
        }
    }

    return false;
}

// The tools a totem spell needs (the core's Spell::CheckItems): the class quests' items, or a relic that serves as them
static bool HasTotemTools(Player const* bot, SpellInfo const& spell)
{
    return std::ranges::all_of(spell.Totem, [bot](uint32 item) { return !item || bot->HasItemCount(item); }) &&
           std::ranges::all_of(spell.TotemCategory,
                               [bot](uint32 category) { return !category || bot->HasItemTotemCategory(category); });
}

// Call of the Elements casts every learned totem on its four bar buttons that is off cooldown, a standing one too, each
// paid in button order (the core's EffectCastButtons). Due when at least two of them would fill a slot that is empty or
// whose totem is more than 30 yards away and can be set, and the bot's mana pays them all
bool CallOfTheElementsTrigger::IsActive()
{
    static constexpr std::pair<uint8, uint8> BUTTONS[] = {{TOTEM_BAR_SLOT_FIRE, SUMMON_SLOT_TOTEM_FIRE},
                                                          {TOTEM_BAR_SLOT_EARTH, SUMMON_SLOT_TOTEM_EARTH},
                                                          {TOTEM_BAR_SLOT_WATER, SUMMON_SLOT_TOTEM_WATER},
                                                          {TOTEM_BAR_SLOT_AIR, SUMMON_SLOT_TOTEM_AIR}};
    std::array<SpellInfo const*, std::size(BUTTONS)> absent{};
    std::size_t missing = 0;
    int32 cost = 0;
    for (auto const& [buttonId, slot] : BUTTONS)
    {
        ActionButton const* const button = bot->GetActionButton(buttonId);
        uint32 const spellId = button && button->GetType() == ACTION_BUTTON_SPELL ? button->GetAction() : 0;
        SpellInfo const* const spellInfo = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
        if (!spellInfo || !bot->HasSpell(spellId) || bot->GetSpellHistory()->HasCooldown(spellId) ||
            !spellInfo->HasAttribute(SPELL_ATTR7_CAN_BE_MULTI_CAST))
            continue;
        ObjectGuid const guid = bot->m_SummonSlot[slot];
        Creature* const totem = guid ? bot->GetMap()->GetCreature(guid) : nullptr;
        if (!totem || totem->GetDistance(bot) > 30.0f)
            absent[missing++] = spellInfo;
        else
            cost += spellInfo->CalcPowerCost(bot, spellInfo->GetSchoolMask());
    }
    if (missing < 2 || !botAI->CanCastSpell(SPELL_CALL_OF_THE_ELEMENTS, bot, true))
        return false;
    // The bags last: a totem whose tool the bot does not carry is neither set nor paid
    uint32 due = 0;
    for (std::size_t i = 0; i < missing; ++i)
        if (HasTotemTools(bot, *absent[i]))
        {
            ++due;
            cost += absent[i]->CalcPowerCost(bot, absent[i]->GetSchoolMask());
        }
    return due >= 2 && static_cast<int32>(bot->GetPower(POWER_MANA)) >= cost;
}

// Totemic Recall (KC.69): the bot knows it (level 30), no boss encounter is in progress, no group member or their pet
// is in combat, and every standing totem is out of reach (TotemRecallRules.h; Mana Tide and Fire Elemental are kept)
bool TotemicRecallTrigger::IsActive()
{
    if (!bot->HasSpell(SPELL_TOTEMIC_RECALL))
        return false;

    Map* map = bot->GetMap();
    if (map && map->IsDungeon())
    {
        InstanceScript* instance = ((InstanceMap*)map)->GetInstanceScript();
        if (instance)
        {
            for (uint32 i = 0; i < instance->GetEncounterCount(); ++i)
            {
                if (instance->GetBossState(i) == IN_PROGRESS)
                    return false;
            }
        }
    }

    Group* group = bot->GetGroup();
    if (group)
    {
        for (Player* member : ReachRule::MembersInReach(bot))
        {
            if (!member)
                continue;

            if (member->IsInCombat())
                return false;

            Pet* pet = member->GetPet();
            if (pet && pet->IsInCombat())
                return false;
        }
    }

    static constexpr std::array<uint8, 4> SLOTS = {SUMMON_SLOT_TOTEM_EARTH, SUMMON_SLOT_TOTEM_FIRE,
                                                   SUMMON_SLOT_TOTEM_WATER, SUMMON_SLOT_TOTEM_AIR};
    std::array<shaman::TotemStand, 4> totems{};
    for (size_t slot = 0; slot < SLOTS.size(); ++slot)
    {
        ObjectGuid const guid = bot->m_SummonSlot[SLOTS[slot]];
        Creature* const totem = guid.IsEmpty() ? nullptr : bot->GetMap()->GetCreature(guid);
        if (!totem)
            continue;

        uint32 const spell = totem->GetUInt32Value(UNIT_CREATED_BY_SPELL);
        bool keeps = false;
        for (size_t i = 0; i < MANA_TIDE_TOTEM_COUNT; ++i)
            keeps = keeps || spell == MANA_TIDE_TOTEM[i];
        for (size_t i = 0; i < FIRE_ELEMENTAL_TOTEM_COUNT; ++i)
            keeps = keeps || spell == FIRE_ELEMENTAL_TOTEM[i];

        totems[slot] = {true, keeps, totem->GetDistance(bot)};
    }

    return shaman::RecallTotems(totems);
}

// Find the active totem strategy for this slot, and return the highest-rank spellId the bot knows for it
static uint32 GetRequiredTotemSpellId(PlayerbotAI* botAI, char const* strategies[],
    uint32 const* spellList[], const size_t spellCounts[], size_t numStrategies)
{
    Player* bot = botAI->GetBot();
    for (size_t i = 0; i < numStrategies; ++i)
    {
        if (botAI->HasStrategy(strategies[i], BOT_STATE_COMBAT))
        {
            // Find the highest-rank spell the bot knows
            for (size_t j = 0; j < spellCounts[i]; ++j)
            {
                if (bot->HasSpell(spellList[i][j]))
                {
                    return spellList[i][j];
                }
            }
        }
    }

    return 0;  // No relevant strategy active, or bot doesn't know any rank
}

bool NoEarthTotemTrigger::IsActive()
{
    // Check if the bot has Stoneskin Totem (required level 4) and prevents the trigger firing if it doesn't
    if (!bot->HasSpell(SPELL_STONESKIN_TOTEM_RANK_1))
        return false;

    ObjectGuid guid = bot->m_SummonSlot[SUMMON_SLOT_TOTEM_EARTH];
    Creature* totem = nullptr;
    uint32 currentSpell = 0;
    if (!guid.IsEmpty())
    {
        totem = bot->GetMap()->GetCreature(guid);
        if (totem)
        {
            currentSpell = totem->GetUInt32Value(UNIT_CREATED_BY_SPELL);
        }
    }

    // Define supported earth totem strategies for this slot:
    static char const* names[] = {"strength of earth", "stoneskin", "tremor", "earthbind"};
    static uint32 const* spells[] = {STRENGTH_OF_EARTH_TOTEM, STONESKIN_TOTEM, TREMOR_TOTEM, EARTHBIND_TOTEM};
    static const size_t counts[] = {STRENGTH_OF_EARTH_TOTEM_COUNT, STONESKIN_TOTEM_COUNT, TREMOR_TOTEM_COUNT,
                                    EARTHBIND_TOTEM_COUNT};

    uint32 requiredSpell = GetRequiredTotemSpellId(botAI, names, spells, counts, 4);

    // EXCEPTION: If Stoneclaw Totem is out and in range, consider the slot "occupied" (do not fire the trigger)
    for (size_t i = 0; i < STONECLAW_TOTEM_COUNT; ++i)
    {
        if (currentSpell == STONECLAW_TOTEM[i] && totem && totem->GetDistance(bot) <= 30.0f)
            return false;
    }

    // A totem that answers an enemy player stands while its reason does
    if (totem && totem->GetDistance(bot) <= 30.0f)
    {
        // a fear that was just used is why Tremor Totem stands, so it stays for one that is spent
        uint32 const may = EnemyPicture::Around(botAI).may;
        if ((may && IsOneOf(EARTHBIND_TOTEM, currentSpell)) ||
            ((may & EnemyPictureRules::Fear) && IsOneOf(TREMOR_TOTEM, currentSpell)))
            return false;
    }

    // If no relevant strategy, only care if the slot is empty or totem is too far away
    if (!requiredSpell)
        return guid.IsEmpty() || !totem || totem->GetDistance(bot) > 30.0f;

    // Fire if slot is empty or wrong totem or totem is too far away
    return !currentSpell || currentSpell != requiredSpell || !totem || totem->GetDistance(bot) > 30.0f;
}

bool NoFireTotemTrigger::IsActive()
{
    // Check if the bot has Searing Totem (required level 10) and prevents the trigger firing if it doesn't
    if (!bot->HasSpell(SPELL_SEARING_TOTEM_RANK_1))
        return false;

    ObjectGuid guid = bot->m_SummonSlot[SUMMON_SLOT_TOTEM_FIRE];
    Creature* totem = nullptr;
    uint32 currentSpell = 0;
    if (!guid.IsEmpty())
    {
        totem = bot->GetMap()->GetCreature(guid);
        if (totem)
        {
            currentSpell = totem->GetUInt32Value(UNIT_CREATED_BY_SPELL);
        }
    }

    // Define supported fire totem strategies for this slot:
    static char const* names[] = {"searing", "magma", "flametongue", "wrath", "frost resistance"};
    static uint32 const* spells[] = {SEARING_TOTEM, MAGMA_TOTEM, FLAMETONGUE_TOTEM, TOTEM_OF_WRATH,
                                     FROST_RESISTANCE_TOTEM};
    static const size_t counts[] = {SEARING_TOTEM_COUNT, MAGMA_TOTEM_COUNT, FLAMETONGUE_TOTEM_COUNT, TOTEM_OF_WRATH_COUNT,
                                    FROST_RESISTANCE_TOTEM_COUNT};

    uint32 requiredSpell = GetRequiredTotemSpellId(botAI, names, spells, counts, 5);

    // EXCEPTION: If Fire Elemental is out and in range, consider the slot "occupied" (do not fire the trigger)
    for (size_t i = 0; i < FIRE_ELEMENTAL_TOTEM_COUNT; ++i)
    {
        if (currentSpell == FIRE_ELEMENTAL_TOTEM[i] && totem && totem->GetDistance(bot) <= 30.0f)
            return false;
    }

    // The area row's Magma Totem likewise stands until it ends (KC.67)
    for (uint32 const magma : MAGMA_TOTEM)
        if (currentSpell == magma && totem && totem->GetDistance(bot) <= 30.0f)
            return false;

    // If no relevant strategy, only care if the slot is empty or totem is too far away
    if (!requiredSpell)
        return guid.IsEmpty() || !totem || totem->GetDistance(bot) > 30.0f;

    // Fire if slot is empty or wrong totem or totem is too far away
    return !currentSpell || currentSpell != requiredSpell || !totem || totem->GetDistance(bot) > 30.0f;
}

bool NoWaterTotemTrigger::IsActive()
{
    // Check if the bot has Healing Stream Totem (required level 20) and prevents the trigger firing if it doesn't
    if (!bot->HasSpell(SPELL_HEALING_STREAM_TOTEM_RANK_1))
        return false;

    ObjectGuid guid = bot->m_SummonSlot[SUMMON_SLOT_TOTEM_WATER];
    Creature* totem = nullptr;
    uint32 currentSpell = 0;
    if (!guid.IsEmpty())
    {
        totem = bot->GetMap()->GetCreature(guid);
        if (totem)
        {
            currentSpell = totem->GetUInt32Value(UNIT_CREATED_BY_SPELL);
        }
    }

    // Define supported water totem strategies for this slot:
    static char const* names[] = {"healing stream", "mana spring", "cleansing", "fire resistance"};
    static uint32 const* spells[] = {HEALING_STREAM_TOTEM, MANA_SPRING_TOTEM, CLEANSING_TOTEM, FIRE_RESISTANCE_TOTEM};
    static const size_t counts[] = {HEALING_STREAM_TOTEM_COUNT, MANA_SPRING_TOTEM_COUNT, CLEANSING_TOTEM_COUNT,
                                    FIRE_RESISTANCE_TOTEM_COUNT};

    uint32 requiredSpell = GetRequiredTotemSpellId(botAI, names, spells, counts, 4);

    // EXCEPTION: If Mana Tide is out and in range, consider the slot "occupied" (do not fire the trigger)
    for (size_t i = 0; i < MANA_TIDE_TOTEM_COUNT; ++i)
    {
        if (currentSpell == MANA_TIDE_TOTEM[i] && totem && totem->GetDistance(bot) <= 30.0f)
            return false;
    }

    // If no relevant strategy, only care if the slot is empty or totem is too far away
    if (!requiredSpell)
    {
        return guid.IsEmpty() || !totem || totem->GetDistance(bot) > 30.0f;
    }

    // Fire if slot is empty or wrong totem or totem is too far away
    return !currentSpell || currentSpell != requiredSpell || !totem || totem->GetDistance(bot) > 30.0f;
}

bool NoAirTotemTrigger::IsActive()
{
    // Check if the bot has Nature Resistance Totem (required level 30) and prevents the trigger firing if it doesn't
    if (!bot->HasSpell(SPELL_NATURE_RESISTANCE_TOTEM_RANK_1))
        return false;

    ObjectGuid guid = bot->m_SummonSlot[SUMMON_SLOT_TOTEM_AIR];
    Creature* totem = nullptr;
    uint32 currentSpell = 0;
    if (!guid.IsEmpty())
    {
        totem = bot->GetMap()->GetCreature(guid);
        if (totem)
        {
            currentSpell = totem->GetUInt32Value(UNIT_CREATED_BY_SPELL);
        }
    }

    // Define supported air totem strategies for this slot:
    static char const* names[] = {"wrath of air", "windfury", "nature resistance", "grounding"};
    static uint32 const* spells[] = {WRATH_OF_AIR_TOTEM, WINDFURY_TOTEM, NATURE_RESISTANCE_TOTEM, GROUNDING_TOTEM};
    static const size_t counts[] = {WRATH_OF_AIR_TOTEM_COUNT, WINDFURY_TOTEM_COUNT, NATURE_RESISTANCE_TOTEM_COUNT,
                                    GROUNDING_TOTEM_COUNT};

    uint32 requiredSpell = GetRequiredTotemSpellId(botAI, names, spells, counts, 4);

    // Grounding Totem that answers an enemy player's cast stands until it took one
    if (totem && totem->GetDistance(bot) <= 30.0f && IsOneOf(GROUNDING_TOTEM, currentSpell) &&
        EnemyPicture::Around(botAI).casters)
        return false;

    // If no relevant strategy, only care if the slot is empty or totem is too far away
    if (!requiredSpell)
    {
        return guid.IsEmpty() || !totem || totem->GetDistance(bot) > 30.0f;
    }

    // Fire if slot is empty or wrong totem or totem is too far away
    return !currentSpell || currentSpell != requiredSpell || !totem || totem->GetDistance(bot) > 30.0f;
}

bool EarthSlotFreeTrigger::IsActive()
{
    Creature* const totem = bot->GetMap()->GetCreature(bot->m_SummonSlot[SUMMON_SLOT_TOTEM_EARTH]);
    return !totem || !totem->IsAlive() || !IsOneOf(STONECLAW_TOTEM, totem->GetUInt32Value(UNIT_CREATED_BY_SPELL));
}

bool StoneclawShieldTrigger::Shields(Player* bot)
{
    return bot->HasAura(SPELL_GLYPH_OF_STONECLAW_TOTEM) && Live::FightsPlayers(bot);
}

bool CastToGroundTrigger::IsActive() { return EnemyPicture::CastToGround(botAI); }

bool SetTotemTrigger::IsActive()
{
   uint32 highestKnownSpell = 0;
   for (size_t i = 0; i < totemSpellIdsCount; ++i)
   {
       const uint32 spellId = totemSpellIds[i];
       if (bot->HasSpell(spellId))
       {
           highestKnownSpell = spellId;
           break;
       }
   }

   if (!highestKnownSpell)
       return false;

   ActionButton const* button = bot->GetActionButton(actionButtonId);
   if (!button || button->GetType() != ACTION_BUTTON_SPELL || button->GetAction() == 0)
       return true;

   if (button->GetAction() != highestKnownSpell)
       return true;

   return false;
}
