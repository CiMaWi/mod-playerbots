/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "RandomItemMgr.h"
#include "PlayerbotsDatabase.h"
#include "DBCStores.h"
#include "ItemTemplate.h"
#include "Playerbots.h"
#include "StrengthRules.h"

std::unordered_set<uint32> RandomItemMgr::itemCache;

class RandomItemGuildTaskPredicate : public RandomItemPredicate
{
public:
    bool Apply(ItemTemplate const* proto) override
    {
        if (!proto)
            return false;

        if (proto->Bonding == BIND_WHEN_PICKED_UP || proto->Bonding == BIND_WHEN_USE ||
            proto->Bonding == BIND_QUEST_ITEM)
            return false;

        if (proto->Quality < ITEM_QUALITY_NORMAL)
            return false;

        if ((proto->Class == ITEM_CLASS_WEAPON || proto->Class == ITEM_CLASS_ARMOR) &&
            proto->Quality >= ITEM_QUALITY_RARE)
            return true;

        if (proto->Class == ITEM_CLASS_CONSUMABLE || proto->Class == ITEM_CLASS_TRADE_GOODS)
            return true;

        return false;
    }
};

class RandomItemGuildTaskRewardPredicate : public RandomItemPredicate
{
public:
    RandomItemGuildTaskRewardPredicate(bool equip, bool rare) : equip(equip), rare(rare) {}

    bool Apply(ItemTemplate const* proto) override
    {
        if (!proto)
            return false;

        if (proto->Bonding == BIND_WHEN_PICKED_UP || proto->Bonding == BIND_WHEN_USE ||
            proto->Bonding == BIND_QUEST_ITEM)
            return false;

        if (proto->Class == ITEM_CLASS_QUEST)
            return false;

        if (equip)
        {
            uint32 desiredQuality = rare ? ITEM_QUALITY_RARE : ITEM_QUALITY_UNCOMMON;
            if (proto->Quality < desiredQuality || proto->Quality >= ITEM_QUALITY_EPIC)
                return false;

            if (proto->Class == ITEM_CLASS_WEAPON || proto->Class == ITEM_CLASS_ARMOR)
                return true;
        }
        else
        {
            uint32 desiredQuality = rare ? ITEM_QUALITY_UNCOMMON : ITEM_QUALITY_NORMAL;
            if (proto->Quality < desiredQuality || proto->Quality >= ITEM_QUALITY_RARE)
                return false;

            if (proto->Class == ITEM_CLASS_CONSUMABLE || proto->Class == ITEM_CLASS_TRADE_GOODS)
                return true;
        }

        return false;
    }

private:
    bool equip;
    bool rare;
};

RandomItemMgr::RandomItemMgr()
{
    InitWeaponProficiency();
    InitPredicates();
    InitViableSlots();
}

RandomItemMgr::~RandomItemMgr()
{
    for (auto& pair : predicates)
        delete pair.second;

    predicates.clear();
}

void RandomItemMgr::Init()
{
    // Prevent double initialization when the reload command is executed.
    // Use exchange so only the first caller continues; others stop.
    // NOTE: If someone implements reload/rebuild hash, update all getters from
    //       returning by reference to returning by value. Also, replace all
    //       DEFAULT_MAX_LEVEL maxLevel with randomBotMaxLevel and clear caches
    //       before processing.
    if (m_initialized.exchange(true))
        return;

    // if (!LoadCacheEquip())
    //     BuildCacheEquip();
    BuildCacheEquipNew();
    BuildCacheAmmo();
    BuildCacheFood();
    BuildCachePotion();
    BuildCacheTrade();
    LoadEnchantmentPool();
}

void RandomItemMgr::InitAfterAhBot()
{
    if (!LoadCacheRandomItem())
        BuildCacheRandomItem();
    DebugCacheRandomItem();
    // if (!LoadCacheRarity())
    //     BuildCacheRarity();
}

bool RandomItemMgr::HandleConsoleCommand(ChatHandler* /*handler*/, char const* args)
{
    if (!args || !*args)
    {
        LOG_ERROR("playerbots", "Usage: rnditem");
        return false;
    }

    return false;
}

RandomItemList RandomItemMgr::Query(uint32 level, RandomItemType type, RandomItemPredicate* predicate) const
{
    auto const levelItr = randomItemCache.find((level - 1) / 10);
    if (levelItr == randomItemCache.end())
        return {};

    auto const typeItr = levelItr->second.find(type);
    if (typeItr == levelItr->second.end())
        return {};

    RandomItemList result;
    for (uint32 const itemId : typeItr->second)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemId);
        if (!proto)
            continue;

        if (predicate && !predicate->Apply(proto))
            continue;

        result.push_back(itemId);
    }

    return result;
}

RandomItemList const& RandomItemMgr::GetEquipment(uint32 level, uint8 clazz, uint8 slot, uint32 quality) const
{
    static RandomItemList const empty;

    level = NormalizeLevel(level);

    BotEquipKey const key(level, clazz, slot, quality);
    auto const itr = equipCache.find(key);
    if (itr == equipCache.end())
        return empty;

    return itr->second;
}

RandomItemList const& RandomItemMgr::GetEquipmentNew(uint32 level, InventoryType invType) const
{
    static RandomItemList const empty;

    level = NormalizeLevel(level);

    auto const levelItr = equipCacheNew.find(level);
    if (levelItr == equipCacheNew.end())
        return empty;

    auto const typeItr = levelItr->second.find(invType);
    if (typeItr == levelItr->second.end())
        return empty;

    return typeItr->second;
}

uint32 RandomItemMgr::GetRandomItem(uint32 level, RandomItemType type, RandomItemPredicate* predicate) const
{
    level = NormalizeLevel(level);

    RandomItemList const list = Query(level, type, predicate);
    if (list.empty())
        return 0;

    return Acore::Containers::SelectRandomContainerElement(list);
}

uint32 RandomItemMgr::GetAmmo(uint32 level, uint32 subClass) const
{
    level = NormalizeLevel(level);

    auto const levelItr = ammoCache.find(level);
    if (levelItr == ammoCache.end())
        return 0;

    auto const subItr = levelItr->second.find(subClass);
    if (subItr == levelItr->second.end() || subItr->second.empty())
        return 0;

    std::vector<uint32> const& ammo = subItr->second;
    if (!sPlayerbotAIConfig.LimitGearExpansion)
        return ammo.front();

    static constexpr uint32 EXPANSION_ITEM_ID_TBC   = 23728; // approx. first item in TBC content (patch 2.0)
    static constexpr uint32 EXPANSION_ITEM_ID_WOTLK = 35570; // approx. first item in WotLK content (patch 3.0)
    uint32 const maxEntryId = level <= 60 ? EXPANSION_ITEM_ID_TBC :
                              level <= 70 ? EXPANSION_ITEM_ID_WOTLK :
                              std::numeric_limits<uint32>::max();

    for (uint32 entry : ammo)
    {
        if (entry < maxEntryId)
            return entry;
    }

    return 0;
}

uint32 RandomItemMgr::GetRandomPotion(uint32 level, uint32 effect) const
{
    level = NormalizeLevel(level);

    auto const levelItr = potionCache.find(level);
    if (levelItr == potionCache.end())
        return 0;

    auto const effectItr = levelItr->second.find(effect);
    if (effectItr == levelItr->second.end() || effectItr->second.empty())
        return 0;

    return Acore::Containers::SelectRandomContainerElement(effectItr->second);
}

uint32 RandomItemMgr::GetRandomFood(uint32 level, uint32 category) const
{
    level = NormalizeLevel(level);

    uint32 const bucket = (level - 1) / 10;

    auto const levelItr = foodCache.find(bucket);
    if (levelItr == foodCache.end())
        return 0;

    auto const catItr = levelItr->second.find(category);
    if (catItr == levelItr->second.end() || catItr->second.empty())
        return 0;

    return Acore::Containers::SelectRandomContainerElement(catItr->second);
}

uint32 RandomItemMgr::GetRandomTrade(uint32 level) const
{
    level = NormalizeLevel(level);
    uint32 const bucket = (level - 1) / 10;

    auto const itr = tradeCache.find(bucket);
    if (itr == tradeCache.end() || itr->second.empty())
        return 0;

    return Acore::Containers::SelectRandomContainerElement(itr->second);
}

float RandomItemMgr::GetItemRarity(uint32 itemId) const
{
    auto const itr = rarityCache.find(itemId);
    return itr != rarityCache.end() ? itr->second : 0.0f;
}

std::vector<uint32> const& RandomItemMgr::GetEnchantmentPool(uint32 entry) const
{
    static std::vector<uint32> const empty;
    auto it = enchPoolCache.find(entry);
    if (it == enchPoolCache.end())
        return empty;
    return it->second;
}

bool RandomItemMgr::CanEquipArmor(ItemTemplate const* proto, uint8 clazz, uint32 level) const
{
    if (!CanEquipArmorKind(proto, clazz, level))
        return false;

    // tabards, and the shields and relics the kind check left in, skip the stat table
    if (proto->InventoryType == INVTYPE_TABARD)
        return true;

    switch (proto->SubClass)
    {
        case ITEM_SUBCLASS_ARMOR_SHIELD:
        case ITEM_SUBCLASS_ARMOR_LIBRAM:
        case ITEM_SUBCLASS_ARMOR_IDOL:
        case ITEM_SUBCLASS_ARMOR_TOTEM:
        case ITEM_SUBCLASS_ARMOR_SIGIL:
            return true;
        default:
            break;
    }

    // skip stats calculation for poor/normal quality items (grey/white)
    if (proto->Quality < ITEM_QUALITY_UNCOMMON)
        return true;

    uint8 sp = 0;
    uint8 ap = 0;
    uint8 tank = 0;

    for (uint8 j = 0; j < MAX_ITEM_PROTO_STATS; ++j)
    {
        // skip items with no stats value
        if (!proto->ItemStat[j].ItemStatValue)
            continue;

        AddItemStats(proto->ItemStat[j].ItemStatType, sp, ap, tank);
    }

    return CanUseItemStats(clazz, sp, ap, tank);
}

bool RandomItemMgr::CanEquipArmorKind(ItemTemplate const* proto, uint8 clazz, uint32 level) const
{
    // skip null proto or invalid class
    if (!proto || clazz >= MAX_CLASSES)
        return false;

    // skip non-armor and out-of-range armor subclasses
    if (proto->Class != ITEM_CLASS_ARMOR || proto->SubClass >= MAX_ITEM_SUBCLASS_ARMOR)
        return false;

    // skip items with no viable equip slot
    if (!GetViableSlots(static_cast<InventoryType>(proto->InventoryType)))
        return false;

    // skip additional checks for tabards - always equippable
    if (proto->InventoryType == INVTYPE_TABARD)
        return true;

    static_assert(
        Strength::ARMOR_CLOTH == ITEM_SUBCLASS_ARMOR_CLOTH && Strength::ARMOR_LEATHER == ITEM_SUBCLASS_ARMOR_LEATHER &&
        Strength::ARMOR_MAIL == ITEM_SUBCLASS_ARMOR_MAIL && Strength::ARMOR_PLATE == ITEM_SUBCLASS_ARMOR_PLATE &&
        Strength::ARMOR_SHIELD == ITEM_SUBCLASS_ARMOR_SHIELD);

    if (proto->SubClass == ITEM_SUBCLASS_ARMOR_SHIELD && Strength::ShieldClass(clazz))
        return true;

    uint32 const requiredSubClass = Strength::ArmorSubclassOf(clazz, level);

    // a relic fits only the class it is made for; its effect is a spell, which the stat table cannot read
    switch (proto->SubClass)
    {
        case ITEM_SUBCLASS_ARMOR_LIBRAM:
            return clazz == CLASS_PALADIN;
        case ITEM_SUBCLASS_ARMOR_IDOL:
            return clazz == CLASS_DRUID;
        case ITEM_SUBCLASS_ARMOR_TOTEM:
            return clazz == CLASS_SHAMAN;
        case ITEM_SUBCLASS_ARMOR_SIGIL:
            return clazz == CLASS_DEATH_KNIGHT;
        default:
            break;
    }

    // the bot's armor subclass only (exempt: cloaks, and the misc subclass of rings, necks, trinkets, shirts and held
    // off-hands, which is no armor kind and needs no armor skill)
    return proto->InventoryType == INVTYPE_CLOAK || proto->SubClass == ITEM_SUBCLASS_ARMOR_MISC ||
           proto->SubClass == requiredSubClass;
}

bool RandomItemMgr::CanEquipWeapon(ItemTemplate const* proto, uint8 clazz) const
{
    // skip null proto or invalid class
    if (!proto || clazz >= MAX_CLASSES)
        return false;

    // skip non-weapon and out-of-range weapon subclasses
    if (proto->Class != ITEM_CLASS_WEAPON || proto->SubClass >= MAX_ITEM_SUBCLASS_WEAPON)
        return false;

    // skip items with no viable equip slot
    if (!GetViableSlots(static_cast<InventoryType>(proto->InventoryType)))
        return false;

    // skip weapons the class has no proficiency for
    return (m_weaponProficiency[clazz] & (1u << proto->SubClass)) != 0;
}

uint32 RandomItemMgr::GetQuestIdForItem(uint32 itemId) const
{
    for (auto const& [id, quest] : sObjectMgr->GetQuestTemplates())
    {
        for (uint32 i = 0; i < quest->GetRewItemsCount(); ++i)
        {
            if (quest->RewardItemId[i] == itemId)
                return quest->GetQuestId();
        }

        for (uint32 i = 0; i < quest->GetRewChoiceItemsCount(); ++i)
        {
            if (quest->RewardChoiceItemId[i] == itemId)
                return quest->GetQuestId();
        }
    }

    return 0;
}

bool RandomItemMgr::IsInternalItem(ItemTemplate const* proto)
{
    if (!proto)
        return false;

    if (proto->HasFlag(ITEM_FLAG_DEPRECATED))
        return true;

    // Templates no loot, vendor or quest hands out, most without armour (world DB, 2026-11-27): copies of tier pieces
    // whose names end in a space, second copies of tier pieces, and an unused copy of a raid's loot
    constexpr uint32 SPACE_NAMED_COPIES_FIRST = 48725;
    constexpr uint32 SPACE_NAMED_COPIES_LAST = 48931;
    constexpr uint32 SECOND_TIER_COPIES_FIRST = 51682;
    constexpr uint32 SECOND_TIER_COPIES_LAST = 51776;
    constexpr uint32 RAID_LOOT_COPIES_FIRST = 53491;
    constexpr uint32 RAID_LOOT_COPIES_LAST = 53509;
    uint32 const id = proto->ItemId;
    if (id >= SPACE_NAMED_COPIES_FIRST && id <= SPACE_NAMED_COPIES_LAST && !proto->Name1.empty() &&
        proto->Name1.back() == ' ')
        return true;
    if ((id >= SECOND_TIER_COPIES_FIRST && id <= SECOND_TIER_COPIES_LAST) ||
        (id >= RAID_LOOT_COPIES_FIRST && id <= RAID_LOOT_COPIES_LAST))
        return true;

    char const* name = proto->Name1.c_str();
    return strstr(name, "NPC ")        ||  // 4859
           strstr(name, "Monster ")    ||  // 574
           strstr(name, "Test")        ||  // 427 -- "(Test)", "Test ", " Test"
           strstr(name, "Deprecated ") ||  // 399
           strstr(name, "[PH]")        ||  // 138
           strstr(name, "TEST")        ||  // 108 -- "(TEST)", "TEST ", " TEST", "(JEFFTEST)"
           strstr(name, "Unused ")     ||  // 19
           strstr(name, "zzOLD")       ||  // 11
           strstr(name, "(test)")      ||  // 8
           strstr(name, "(OLD)")       ||  // 7
           strstr(name, "QR")          ||  // 5
           strstr(name, "2200 ");          // 4
}

bool RandomItemMgr::IsValidItem(ItemTemplate const* proto)
{
    if (!proto)
        return false;

    // check items with no item level
    if (proto->ItemLevel == 0)
        return false;

    // check temporary/expiring items
    if (proto->Duration)
        return false;

    // check area-, or map-restricted items
    if (proto->Area || proto->Map)
        return false;

    // check city-rank-, or pvp-rank-restricted items
    if (proto->RequiredCityRank || proto->RequiredHonorRank)
        return false;

    // check class-restricted items
    if ((proto->AllowableClass & CLASSMASK_ALL_PLAYABLE) == 0)
        return false;

    constexpr uint32 RACEMASK_ALL_PLAYABLE =
        (1 << (RACE_HUMAN - 1))         |
        (1 << (RACE_ORC - 1))           |
        (1 << (RACE_DWARF - 1))         |
        (1 << (RACE_NIGHTELF - 1))      |
        (1 << (RACE_UNDEAD_PLAYER - 1)) |
        (1 << (RACE_TAUREN - 1))        |
        (1 << (RACE_GNOME - 1))         |
        (1 << (RACE_TROLL - 1))         |
        (1 << (RACE_BLOODELF - 1))      |
        (1 << (RACE_DRAENEI - 1));

    // check race-restricted items
    if ((proto->AllowableRace & RACEMASK_ALL_PLAYABLE) == 0)
        return false;

    // check test/internal items
    if (IsInternalItem(proto))
        return false;

    // skip items flagged as unobtainable
    if (sPlayerbotAIConfig.UnobtainableItems.contains(proto->ItemId))
        return false;

    return true;
}

static bool IsCraftedBySpellInfo(uint32 itemId, SpellInfo const* spellInfo)
{
    for (uint8 x = 0; x < MAX_SPELL_REAGENTS; ++x)
    {
        if (spellInfo->Reagent[x] <= 0)
            continue;

        if (itemId == static_cast<uint32>(spellInfo->Reagent[x]))
            return true;
    }

    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
    {
        if (spellInfo->Effects[i].Effect == SPELL_EFFECT_CREATE_ITEM &&
            spellInfo->Effects[i].ItemType == itemId)
            return true;
    }

    return false;
}

static bool IsCraftedBySpell(uint32 itemId, uint32 spellId)
{
    SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
    if (!spellInfo)
        return false;

    if (IsCraftedBySpellInfo(itemId, spellInfo))
        return true;

    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
    {
        SpellInfo const* triggerSpellInfo = sSpellMgr->GetSpellInfo(spellInfo->Effects[i].TriggerSpell);
        if (!triggerSpellInfo)
            continue;

        if (IsCraftedBySpellInfo(itemId, triggerSpellInfo))
            return true;
    }

    return false;
}

static bool IsCraftedBySkill(uint32 itemId, uint32 skillId)
{
    for (SkillLineAbilityEntry const* skillLine : GetSkillLineAbilitiesBySkillLine(skillId))
    {
        if (IsCraftedBySpell(itemId, skillLine->Spell))
            return true;
    }

    std::vector<ItemTemplate*> const* itemTemplates = sObjectMgr->GetItemTemplateStoreFast();
    for (ItemTemplate const* recipe : *itemTemplates)
    {
        if (!recipe || recipe->Class != ITEM_CLASS_RECIPE)
            continue;

        uint32 skillType = 0;
        switch (recipe->SubClass)
        {
            case ITEM_SUBCLASS_LEATHERWORKING_PATTERN: skillType = SKILL_LEATHERWORKING; break;
            case ITEM_SUBCLASS_TAILORING_PATTERN:      skillType = SKILL_TAILORING; break;
            case ITEM_SUBCLASS_ENGINEERING_SCHEMATIC:  skillType = SKILL_ENGINEERING; break;
            case ITEM_SUBCLASS_BLACKSMITHING:          skillType = SKILL_BLACKSMITHING; break;
            case ITEM_SUBCLASS_COOKING_RECIPE:         skillType = SKILL_COOKING; break;
            case ITEM_SUBCLASS_ALCHEMY_RECIPE:         skillType = SKILL_ALCHEMY; break;
            case ITEM_SUBCLASS_FIRST_AID_MANUAL:       skillType = SKILL_FIRST_AID; break;
            case ITEM_SUBCLASS_ENCHANTING_FORMULA:     skillType = SKILL_ENCHANTING; break;
            case ITEM_SUBCLASS_JEWELCRAFTING_RECIPE:   skillType = SKILL_JEWELCRAFTING; break;
            case ITEM_SUBCLASS_FISHING_MANUAL:         skillType = SKILL_FISHING; break;
            default: break;
        }

        if (!skillType)
            continue;

        for (uint32 i = 0; i < MAX_ITEM_PROTO_SPELLS; ++i)
        {
            if (IsCraftedBySpell(itemId, recipe->Spells[i].SpellId))
                return true;
        }
    }

    return false;
}

bool RandomItemMgr::IsUsedBySkill(ItemTemplate const* proto, uint32 skillId)
{
    if (!proto)
        return false;

    if (itemCache.contains(proto->ItemId))
        return true;

    switch (proto->Class)
    {
        case ITEM_CLASS_TRADE_GOODS:
        case ITEM_CLASS_MISC:
        case ITEM_CLASS_REAGENT:
        case ITEM_CLASS_GEM:
            if (IsCraftedBySkill(proto->ItemId, skillId))
            {
                itemCache.insert(proto->ItemId);
                return true;
            }
            break;
        default:
            break;
    }

    return false;
}

static uint32 GetWeaponSkillId(uint32 subClass)
{
    switch (subClass)
    {
        case ITEM_SUBCLASS_WEAPON_AXE:      return SKILL_AXES;
        case ITEM_SUBCLASS_WEAPON_AXE2:     return SKILL_2H_AXES;
        case ITEM_SUBCLASS_WEAPON_BOW:      return SKILL_BOWS;
        case ITEM_SUBCLASS_WEAPON_GUN:      return SKILL_GUNS;
        case ITEM_SUBCLASS_WEAPON_MACE:     return SKILL_MACES;
        case ITEM_SUBCLASS_WEAPON_MACE2:    return SKILL_2H_MACES;
        case ITEM_SUBCLASS_WEAPON_POLEARM:  return SKILL_POLEARMS;
        case ITEM_SUBCLASS_WEAPON_SWORD:    return SKILL_SWORDS;
        case ITEM_SUBCLASS_WEAPON_SWORD2:   return SKILL_2H_SWORDS;
        case ITEM_SUBCLASS_WEAPON_STAFF:    return SKILL_STAVES;
        case ITEM_SUBCLASS_WEAPON_FIST:     return SKILL_FIST_WEAPONS;
        case ITEM_SUBCLASS_WEAPON_DAGGER:   return SKILL_DAGGERS;
        case ITEM_SUBCLASS_WEAPON_THROWN:   return SKILL_THROWN;
        case ITEM_SUBCLASS_WEAPON_CROSSBOW: return SKILL_CROSSBOWS;
        case ITEM_SUBCLASS_WEAPON_WAND:     return SKILL_WANDS;
        default:                            return SKILL_NONE;
    }
}

void RandomItemMgr::InitWeaponProficiency()
{
    m_weaponProficiency.fill(0);

    // Weapon proficiencies are class-based, but SkillRaceClassInfo splits some rows by race: a hunter's daggers, guns
    // and one-handed axes and a druid's daggers and maces name only races that can be that class, never humans. So a
    // class holds a weapon skill when a race it is played with holds it; the start outfits list those race and class
    // pairs (a DBC, loaded with SkillRaceClassInfo)
    for (CharStartOutfitEntry const* outfit : sCharStartOutfitStore)
    {
        uint8 const cls = outfit->Class;
        if (!outfit->Race || !cls || cls >= MAX_CLASSES || !((1u << (cls - 1)) & CLASSMASK_ALL_PLAYABLE))
            continue;

        for (uint32 subClass = 0; subClass < MAX_ITEM_SUBCLASS_WEAPON; ++subClass)
        {
            uint32 const skillId = GetWeaponSkillId(subClass);
            if (!skillId)
                continue;  // ITEM_SUBCLASS_WEAPON_SPEAR, FISHING_POLE, OBSOLETE, etc.

            if (GetSkillRaceClassInfo(skillId, outfit->Race, cls))
                m_weaponProficiency[cls] |= (1u << subClass);
        }
    }
}

void RandomItemMgr::InitPredicates()
{
    predicates[RANDOM_ITEM_GUILD_TASK] = new RandomItemGuildTaskPredicate();
    predicates[RANDOM_ITEM_GUILD_TASK_REWARD_EQUIP_GREEN] = new RandomItemGuildTaskRewardPredicate(true, false);
    predicates[RANDOM_ITEM_GUILD_TASK_REWARD_EQUIP_BLUE] = new RandomItemGuildTaskRewardPredicate(true, true);
    predicates[RANDOM_ITEM_GUILD_TASK_REWARD_TRADE] = new RandomItemGuildTaskRewardPredicate(false, false);
    predicates[RANDOM_ITEM_GUILD_TASK_REWARD_TRADE_RARE] = new RandomItemGuildTaskRewardPredicate(false, true);
}

void RandomItemMgr::InitViableSlots()
{
    auto addEquipmentSlot = [&](InventoryType invType, EquipmentSlots slot)
    {
        viableSlots[invType].push_back(slot);
    };

    addEquipmentSlot(INVTYPE_HEAD,           EQUIPMENT_SLOT_HEAD);
    addEquipmentSlot(INVTYPE_NECK,           EQUIPMENT_SLOT_NECK);
    addEquipmentSlot(INVTYPE_SHOULDERS,      EQUIPMENT_SLOT_SHOULDERS);
    addEquipmentSlot(INVTYPE_BODY,           EQUIPMENT_SLOT_BODY);
    addEquipmentSlot(INVTYPE_CHEST,          EQUIPMENT_SLOT_CHEST);
    addEquipmentSlot(INVTYPE_ROBE,           EQUIPMENT_SLOT_CHEST);
    addEquipmentSlot(INVTYPE_WAIST,          EQUIPMENT_SLOT_WAIST);
    addEquipmentSlot(INVTYPE_LEGS,           EQUIPMENT_SLOT_LEGS);
    addEquipmentSlot(INVTYPE_FEET,           EQUIPMENT_SLOT_FEET);
    addEquipmentSlot(INVTYPE_WRISTS,         EQUIPMENT_SLOT_WRISTS);
    addEquipmentSlot(INVTYPE_HANDS,          EQUIPMENT_SLOT_HANDS);
    addEquipmentSlot(INVTYPE_FINGER,         EQUIPMENT_SLOT_FINGER1);
    addEquipmentSlot(INVTYPE_FINGER,         EQUIPMENT_SLOT_FINGER2);
    addEquipmentSlot(INVTYPE_TRINKET,        EQUIPMENT_SLOT_TRINKET1);
    addEquipmentSlot(INVTYPE_TRINKET,        EQUIPMENT_SLOT_TRINKET2);

    addEquipmentSlot(INVTYPE_WEAPON,         EQUIPMENT_SLOT_MAINHAND);
    addEquipmentSlot(INVTYPE_2HWEAPON,       EQUIPMENT_SLOT_MAINHAND);
    addEquipmentSlot(INVTYPE_WEAPONMAINHAND, EQUIPMENT_SLOT_MAINHAND);

    addEquipmentSlot(INVTYPE_WEAPON,         EQUIPMENT_SLOT_OFFHAND);
    addEquipmentSlot(INVTYPE_WEAPONOFFHAND,  EQUIPMENT_SLOT_OFFHAND);
    addEquipmentSlot(INVTYPE_SHIELD,         EQUIPMENT_SLOT_OFFHAND);
    addEquipmentSlot(INVTYPE_HOLDABLE,       EQUIPMENT_SLOT_OFFHAND);

    addEquipmentSlot(INVTYPE_RANGED,         EQUIPMENT_SLOT_RANGED);
    addEquipmentSlot(INVTYPE_THROWN,         EQUIPMENT_SLOT_RANGED);
    addEquipmentSlot(INVTYPE_RANGEDRIGHT,    EQUIPMENT_SLOT_RANGED);
    addEquipmentSlot(INVTYPE_RELIC,          EQUIPMENT_SLOT_RANGED);

    addEquipmentSlot(INVTYPE_TABARD,         EQUIPMENT_SLOT_TABARD);
    addEquipmentSlot(INVTYPE_CLOAK,          EQUIPMENT_SLOT_BACK);
}

bool RandomItemMgr::LoadCacheEquip()
{
    uint32 const oldMSTime = getMSTime();

    LOG_INFO("server.loading", "Loading equipment cache...");

    PreparedQueryResult result =
        PlayerbotsDatabase.Query(PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_EQUIP_CACHE));

    if (!result)
    {
        LOG_WARN("server.loading", ">> Loaded 0 equipment items. DB table `playerbots_equip_cache` is empty!");
        LOG_INFO("server.loading", " ");
        return false;
    }

    uint32 count = 0;
    do
    {
        Field* fields  = result->Fetch();
        uint8  clazz   = fields[0].Get<uint8>();
        uint32 level   = fields[1].Get<uint32>();
        uint8  slot    = fields[2].Get<uint8>();
        uint32 quality = fields[3].Get<uint32>();
        uint32 itemId  = fields[4].Get<uint32>();

        BotEquipKey key(level, clazz, slot, quality);
        equipCache[key].push_back(itemId);

        ++count;
    } while (result->NextRow());

    LOG_INFO("server.loading", ">> Loaded {} equipment records in {} ms", count, GetMSTimeDiffToNow(oldMSTime));
    LOG_INFO("server.loading", " ");

    return true;
}

bool RandomItemMgr::LoadCacheRandomItem()
{
    uint32 const oldMSTime = getMSTime();

    LOG_INFO("server.loading", "Loading random item cache...");

    PreparedQueryResult result =
        PlayerbotsDatabase.Query(PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_RNDITEM_CACHE));

    if (!result)
    {
        LOG_WARN("server.loading", ">> Loaded 0 random items. DB table `playerbots_rnditem_cache` is empty!");
        LOG_INFO("server.loading", " ");
        return false;
    }

    uint32 count = 0;
    do
    {
        Field* fields = result->Fetch();
        uint32 bucket = fields[0].Get<uint32>();
        uint32 type   = fields[1].Get<uint32>();
        uint32 itemId = fields[2].Get<uint32>();

        RandomItemType const rit = static_cast<RandomItemType>(type);

        randomItemCache[bucket][rit].push_back(itemId);

        ++count;
    } while (result->NextRow());

    LOG_INFO("server.loading", ">> Loaded {} random item records in {} ms", count, GetMSTimeDiffToNow(oldMSTime));
    LOG_INFO("server.loading", " ");

    return true;
}

bool RandomItemMgr::LoadCacheRarity()
{
    uint32 const oldMSTime = getMSTime();

    LOG_INFO("server.loading", "Loading items rarity cache...");

    PreparedQueryResult result =
        PlayerbotsDatabase.Query(PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_RARITY_CACHE));

    if (!result)
    {
        LOG_WARN("server.loading", ">> Loaded 0 rarity items. DB table `playerbots_rarity_cache` is empty!");
        LOG_INFO("server.loading", " ");
        return false;
    }

    do
    {
        Field* fields = result->Fetch();
        uint32 itemId = fields[0].Get<uint32>();
        float rarity  = fields[1].Get<float>();

        rarityCache[itemId] = rarity;
    } while (result->NextRow());

    LOG_INFO("server.loading", ">> Loaded {} items rarity records in {} ms", rarityCache.size(),
             GetMSTimeDiffToNow(oldMSTime));
    LOG_INFO("server.loading", " ");

    return true;
}

void RandomItemMgr::LoadEnchantmentPool()
{
    enchPoolCache.clear();

    QueryResult result = WorldDatabase.Query("SELECT entry, ench FROM item_enchantment_template");
    if (!result)
    {
        LOG_WARN("playerbots", "item_enchantment_template empty; bot autogear cannot evaluate random suffixes");
        return;
    }

    uint32 count = 0;
    do
    {
        Field* fields = result->Fetch();
        uint32 entry = fields[0].Get<uint32>();
        uint32 ench = fields[1].Get<uint32>();
        enchPoolCache[entry].push_back(ench);
        ++count;
    } while (result->NextRow());

    LOG_INFO("playerbots", "Loaded {} item enchantment pool rows for bot autogear", count);
}

void RandomItemMgr::BuildCacheRandomItem()
{
    uint32 const oldMSTime = getMSTime();

    ItemTemplateContainer const* itemTemplates = sObjectMgr->GetItemTemplateStore();
    LOG_INFO("server.loading", "Building random item cache from {} items", itemTemplates->size());

    PlayerbotsDatabaseTransaction trans = PlayerbotsDatabase.BeginTransaction();

    uint32 count = 0;
    for (auto const& itr : *itemTemplates)
    {
        ItemTemplate const* proto = &itr.second;

        // skip items that fail basic validatoin (level, duration, flags, etc.)
        if (!IsValidItem(proto))
            continue;

        // skip items with no sell price
        if (proto->SellPrice == 0)
            continue;

        uint32 const level = proto->ItemLevel;
        uint32 const bucket = (level - 1) / 10;

        for (uint8 type = RANDOM_ITEM_GUILD_TASK; type <= RANDOM_ITEM_GUILD_TASK_REWARD_TRADE_RARE; ++type)
        {
            RandomItemType const rit = static_cast<RandomItemType>(type);
            if (predicates[rit] && !predicates[rit]->Apply(proto))
                continue;

            randomItemCache[bucket][rit].push_back(itr.first);
            ++count;

            PlayerbotsDatabasePreparedStatement* stmt =
                PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_INS_RNDITEM_CACHE);
            stmt->SetData(0, bucket);
            stmt->SetData(1, type);
            stmt->SetData(2, itr.first);
            trans->Append(stmt);
        }
    }

    PlayerbotsDatabase.CommitTransaction(trans);

    LOG_INFO("server.loading", ">> Cached total {} random items in {} ms", count, GetMSTimeDiffToNow(oldMSTime));
    LOG_INFO("server.loading", " ");
}

void RandomItemMgr::BuildCacheEquip()
{
    uint32 const oldMSTime = getMSTime();

    LOG_INFO("server.loading", "Building equipment cache for {} levels...", DEFAULT_MAX_LEVEL);

    ItemTemplateContainer const* itemTemplates = sObjectMgr->GetItemTemplateStore();

    PlayerbotsDatabaseTransaction trans = PlayerbotsDatabase.BeginTransaction();

    bool weaponOK = false;
    bool armorOKBelow40Lvl = false;
    bool armorOKAbove40Lvl = false;

    uint32 count = 0;
    for (auto const& itr : *itemTemplates)
    {
        ItemTemplate const* proto = &itr.second;

        // skip non-equipment classes
        if (proto->Class != ITEM_CLASS_WEAPON && proto->Class != ITEM_CLASS_ARMOR)
            continue;

        // skip legendary, artifact and heirloom quality
        if (proto->Quality > ITEM_QUALITY_EPIC)
            continue;

        // skip items that fail basic validatoin (level, duration, flags, etc.)
        if (!IsValidItem(proto))
            continue;

        // skip items with no viable equip slot
        auto const* slots = GetViableSlots(static_cast<InventoryType>(proto->InventoryType));
        if (!slots)
            continue;

        for (uint8 clazz = CLASS_WARRIOR; clazz < MAX_CLASSES; ++clazz)
        {
            // skip non-playable classes
            if (((1u << (clazz - 1)) & CLASSMASK_ALL_PLAYABLE) == 0)
                continue;

            // skip classes that cannot use this item
            if ((proto->AllowableClass & (1u << (clazz - 1))) == 0)
                continue;

            // cache CanEquip results before processing level loop
            weaponOK          = proto->Class == ITEM_CLASS_WEAPON && CanEquipWeapon(proto, clazz);
            armorOKBelow40Lvl = proto->Class == ITEM_CLASS_ARMOR  && CanEquipArmor(proto, clazz, 1);
            armorOKAbove40Lvl = proto->Class == ITEM_CLASS_ARMOR  && CanEquipArmor(proto, clazz, 40);

            for (uint32 level = 1; level <= DEFAULT_MAX_LEVEL; ++level)
            {
                // skip if item cannot be equipped at this level
                if (!CanEquipItem(proto, level))
                    continue;

                // skip weapons the class cannot use
                if (proto->Class == ITEM_CLASS_WEAPON && !weaponOK)
                    continue;

                // skip armor the class cannot use at this level bracket
                if (proto->Class == ITEM_CLASS_ARMOR)
                {
                    if ((level < 40 && !armorOKBelow40Lvl) || (level >= 40 && !armorOKAbove40Lvl))
                        continue;
                }

                for (EquipmentSlots slot : *slots)
                {
                    BotEquipKey key(level, clazz, static_cast<uint8>(slot), proto->Quality);

                    equipCache[key].push_back(itr.first);
                    ++count;

                    PlayerbotsDatabasePreparedStatement* stmt =
                        PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_INS_EQUIP_CACHE);
                    stmt->SetData(0, clazz);
                    stmt->SetData(1, level);
                    stmt->SetData(2, slot);
                    stmt->SetData(3, proto->Quality);
                    stmt->SetData(4, proto->ItemId);
                    trans->Append(stmt);
                }
            }
        }
    }

    PlayerbotsDatabase.CommitTransaction(trans);

    LOG_INFO("server.loading", ">> Cached total {} equipment entries in {} ms", count, GetMSTimeDiffToNow(oldMSTime));
    LOG_INFO("server.loading", " ");
}

void RandomItemMgr::BuildCacheEquipNew()
{
    uint32 const oldMSTime = getMSTime();

    LOG_INFO("server.loading", "Building equipment cache (new) for {} levels...", DEFAULT_MAX_LEVEL);

    std::unordered_set<uint32> questItemIds;
    uint32 count = 0;

    auto processQuestItem = [&](uint32 itemId, int32 itemQuestLevel)
    {
        // skip empty or already-processed item ids
        if (!itemId || questItemIds.contains(itemId))
            return;

        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemId);
        if (!proto)
            return;

        // skip non-equipment classes
        if (proto->Class != ITEM_CLASS_WEAPON && proto->Class != ITEM_CLASS_ARMOR)
            return;

        // skip legendary, artifact and heirloom quality
        if (proto->Quality > ITEM_QUALITY_EPIC)
            return;

        // skip items that fail basic validatoin (level, duration, flags, etc.)
        if (!IsValidItem(proto))
            return;

        // skip items with no viable equip slot
        InventoryType invType = static_cast<InventoryType>(proto->InventoryType);
        if (!GetViableSlots(invType))
            return;

        uint32 const requiredLevel = static_cast<uint32>(
            std::max(0, std::max(static_cast<int32>(proto->RequiredLevel), itemQuestLevel)));

        equipCacheNew[requiredLevel][invType].push_back(itemId);
        questItemIds.insert(itemId);
        ++count;
    };

    for (auto const& [_, quest] : sObjectMgr->GetQuestTemplates())
    {
        // skip repeatable quests
        if (quest->IsRepeatable())
            continue;

        // skip quests with invalid or out-of-range level
        int32 const questLevel = quest->GetQuestLevel();
        if (questLevel <= 0 || static_cast<uint32>(questLevel) > DEFAULT_MAX_LEVEL)
            continue;

        // skip class-restricted quests
        if (quest->GetRequiredClasses())
            continue;

        for (uint32 i = 0; i < quest->GetRewItemsCount(); ++i)
            processQuestItem(quest->RewardItemId[i], questLevel);

        for (uint32 i = 0; i < quest->GetRewChoiceItemsCount(); ++i)
            processQuestItem(quest->RewardChoiceItemId[i], questLevel);
    }

    ItemTemplateContainer const* itemTemplates = sObjectMgr->GetItemTemplateStore();
    for (auto const& itr : *itemTemplates)
    {
        ItemTemplate const* proto = &itr.second;

        // skip non-equipment classes
        if (proto->Class != ITEM_CLASS_WEAPON && proto->Class != ITEM_CLASS_ARMOR)
            continue;

        // skip legendary, artifact and heirloom quality
        if (proto->Quality > ITEM_QUALITY_EPIC)
            continue;

        // skip items already added from quests
        if (questItemIds.contains(proto->ItemId))
            continue;

        // skip items that fail basic validatoin (level, duration, flags, etc.)
        if (!IsValidItem(proto))
            continue;

        // skip items with no viable equip slot
        InventoryType invType = static_cast<InventoryType>(proto->InventoryType);
        if (!GetViableSlots(invType))
            continue;

        equipCacheNew[proto->RequiredLevel][invType].push_back(proto->ItemId);
        ++count;
    }

    LOG_INFO("server.loading", ">> Cached total {} equipment entries in {} ms", count, GetMSTimeDiffToNow(oldMSTime));
    LOG_INFO("server.loading", " ");
}

void RandomItemMgr::BuildCacheAmmo()
{
    uint32 const oldMSTime = getMSTime();

    LOG_INFO("server.loading", "Building ammo cache for {} levels...", DEFAULT_MAX_LEVEL);

    struct AmmoEntry
    {
        uint32 entry;
        uint32 subClass;
        uint32 itemLevel;
        uint32 requiredLevel;
        uint32 stackable;
    };

    std::vector<AmmoEntry> ammoItems;

    ItemTemplateContainer const* itemTemplates = sObjectMgr->GetItemTemplateStore();
    for (auto const& itr : *itemTemplates)
    {
        ItemTemplate const* proto = &itr.second;

        // skip non-projectile items
        if (proto->Class != ITEM_CLASS_PROJECTILE)
            continue;

        // skip non-arrow and non-bullet subclasses
        if (proto->SubClass != ITEM_SUBCLASS_ARROW && proto->SubClass != ITEM_SUBCLASS_BULLET)
            continue;

        // skip items that fail basic validatoin (level, duration, flags, etc.)
        if (!IsValidItem(proto))
            continue;

        // skip items with no required level
        // NOTE: This filters only three items: 3464 (Feathered Arrow), 3465
        //       (Exploding Shot), and 4960 (Flash Pellet). In theory we could
        //       set RequiredLevel = ItemLevel and use that instead.
        if (proto->RequiredLevel == 0)
            continue;

        // skip items with no damage value
        if (proto->Damage[0].DamageMin == 0.0f)
            continue;

        ammoItems.push_back({itr.first, proto->SubClass, proto->ItemLevel, proto->RequiredLevel,
                            proto->GetMaxStackSize()});
    }

    // we want higher stack sizes first, then higher item levels, to ensure bots
    // use the best available ammo for their current level
    std::sort(ammoItems.begin(), ammoItems.end(), [](AmmoEntry const& a, AmmoEntry const& b)
    {
        if (a.stackable != b.stackable)
            return a.stackable > b.stackable;
        return a.itemLevel > b.itemLevel;
    });

    uint32 count = 0;
    for (uint32 level = 1; level <= DEFAULT_MAX_LEVEL; ++level)
    {
        for (AmmoEntry const& ammo : ammoItems)
        {
            // skip ammo above bot's current level
            if (ammo.requiredLevel > level)
                continue;

            ammoCache[level][ammo.subClass].push_back(ammo.entry);
            ++count;
        }
    }

    LOG_INFO("server.loading", ">> Cached total {} ammo entries in {} ms", count, GetMSTimeDiffToNow(oldMSTime));
    LOG_INFO("server.loading", " ");
}

void RandomItemMgr::BuildCacheFood()
{
    uint32 const oldMSTime = getMSTime();

    LOG_INFO("server.loading", "Building food cache for {} levels...", DEFAULT_MAX_LEVEL);

    constexpr uint32 MAX_FOOD_LEVEL_DELTA = 10;

    uint32 count = 0;
    ItemTemplateContainer const* itemTemplates = sObjectMgr->GetItemTemplateStore();
    for (auto const& itr : *itemTemplates)
    {
        ItemTemplate const* proto = &itr.second;

        // skip non-consumable items
        if (proto->Class != ITEM_CLASS_CONSUMABLE)
            continue;

        // skip non-food and non-consumable subclasses
        if (proto->SubClass != ITEM_SUBCLASS_CONSUMABLE && proto->SubClass != ITEM_SUBCLASS_FOOD)
            continue;

        // skip bound items
        if (proto->Bonding != NO_BIND)
            continue;

        // skip items that fail basic validatoin (level, duration, flags, etc.)
        if (!IsValidItem(proto))
            continue;

        // skip items requiring a profession skill
        if (proto->RequiredSkill)
            continue;

        // skip items that are neither food nor drink
        if (proto->Spells[0].SpellCategory != SPELL_CATEGORY_FOOD &&
            proto->Spells[0].SpellCategory != SPELL_CATEGORY_DRINK)
            continue;

        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(proto->Spells[0].SpellId);
        if (!spellInfo)
            continue;

        // skip items with spell effect inebriate (alcohol)
        if (spellInfo->HasEffect(SPELL_EFFECT_INEBRIATE))
            continue;

        uint32 requiredLevel = proto->RequiredLevel;
        uint32 category = proto->Spells[0].SpellCategory;
        for (uint32 level = 1; level <= DEFAULT_MAX_LEVEL; level += 10)
        {
            if (requiredLevel)
            {
                // skip items above the level bucket
                if (requiredLevel > level)
                    continue;

                // skip items below the level bucket window
                if (level > MAX_FOOD_LEVEL_DELTA && requiredLevel < level - MAX_FOOD_LEVEL_DELTA)
                    continue;
            }

            foodCache[(level - 1) / 10][category].push_back(itr.first);
            ++count;
        }
    }

    LOG_INFO("server.loading", ">> Cached total {} food entries in {} ms", count, GetMSTimeDiffToNow(oldMSTime));
    LOG_INFO("server.loading", " ");
}

void RandomItemMgr::BuildCachePotion()
{
    uint32 const oldMSTime = getMSTime();

    LOG_INFO("server.loading", "Building potion cache for {} levels...", DEFAULT_MAX_LEVEL);

    constexpr uint32 MAX_POTION_LEVEL_DELTA = 13;

    uint32 count = 0;
    ItemTemplateContainer const* itemTemplates = sObjectMgr->GetItemTemplateStore();
    for (auto const& itr : *itemTemplates)
    {
        ItemTemplate const* proto = &itr.second;

        // skip non-consumable items
        if (proto->Class != ITEM_CLASS_CONSUMABLE)
            continue;

        // skip non-potion and non-flask subclasses
        if (proto->SubClass != ITEM_SUBCLASS_POTION && proto->SubClass != ITEM_SUBCLASS_FLASK)
            continue;

        // skip bound items
        if (proto->Bonding != NO_BIND)
            continue;

        // skip items that fail basic validatoin (level, duration, flags, etc.)
        if (!IsValidItem(proto))
            continue;

        // skip items requiring a profession skill
        if (proto->RequiredSkill)
            continue;

        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(proto->Spells[0].SpellId);
        if (!spellInfo)
            continue;

        // skip potions whose primary effect is not heal or energize
        if (spellInfo->Effects[EFFECT_0].Effect != SPELL_EFFECT_HEAL &&
            spellInfo->Effects[EFFECT_0].Effect != SPELL_EFFECT_ENERGIZE)
            continue;

        if (spellInfo->Effects[EFFECT_0].Effect == SPELL_EFFECT_ENERGIZE &&
            spellInfo->Effects[EFFECT_0].MiscValue != POWER_MANA)
            continue;

        // do not accept potions/flasks with more than one spell effects, only
        // first one effect (EFFECT_0) should be set and eq. heal/energize
        bool hasOtherEffects = false;
        for (uint8 i = EFFECT_1; i < MAX_SPELL_EFFECTS; ++i)
        {
            if (spellInfo->Effects[i].Effect != 0)
            {
                hasOtherEffects = true;
                break;
            }
        }

        // skip potions with secondary spell effects
        if (hasOtherEffects)
            continue;

        uint32 requiredLevel = proto->RequiredLevel;
        uint32 effect = spellInfo->Effects[EFFECT_0].Effect;
        for (uint32 level = std::max(1u, requiredLevel); level <= DEFAULT_MAX_LEVEL; ++level)
        {
            // skip levels outside the potion relevance window
            if (level > MAX_POTION_LEVEL_DELTA && level - requiredLevel > MAX_POTION_LEVEL_DELTA)
                break;

            potionCache[level][effect].push_back(itr.first);
            ++count;
        }
    }

    LOG_INFO("server.loading", ">> Cached total {} potion entries in {} ms", count, GetMSTimeDiffToNow(oldMSTime));
    LOG_INFO("server.loading", " ");
}

void RandomItemMgr::BuildCacheTrade()
{
    uint32 const oldMSTime = getMSTime();

    LOG_INFO("server.loading", "Building trade cache for {} levels...", DEFAULT_MAX_LEVEL);

    constexpr uint32 MAX_TRADE_LEVEL_DELTA = 10;

    uint32 count = 0;
    ItemTemplateContainer const* itemTemplates = sObjectMgr->GetItemTemplateStore();
    for (auto const& itr : *itemTemplates)
    {
        ItemTemplate const* proto = &itr.second;

        // skip non-trade-goods
        if (proto->Class != ITEM_CLASS_TRADE_GOODS)
            continue;

        // skip bound items
        if (proto->Bonding != NO_BIND)
            continue;

        // skip items that fail basic validatoin (level, duration, flags, etc.)
        if (!IsValidItem(proto))
            continue;

        // skip items requiring a profession skill
        if (proto->RequiredSkill)
            continue;

        uint32 requiredLevel = proto->RequiredLevel;
        for (uint32 level = 1; level <= DEFAULT_MAX_LEVEL; level += 10)
        {
            // skip items whose item level is below the current bucket
            if (proto->ItemLevel < level)
                continue;

            if (requiredLevel)
            {
                // skip items above the level bucket
                if (requiredLevel > level)
                    continue;

                // skip items below the level bucket window
                if (level > MAX_TRADE_LEVEL_DELTA && requiredLevel < level - MAX_TRADE_LEVEL_DELTA)
                    continue;
            }

            tradeCache[(level - 1) / 10].push_back(itr.first);
            ++count;
        }
    }

    LOG_INFO("server.loading", ">> Cached total {} trade entries in {} ms", count, GetMSTimeDiffToNow(oldMSTime));
    LOG_INFO("server.loading", " ");
}

void RandomItemMgr::BuildCacheRarity()
{
    uint32 const oldMSTime = getMSTime();

    LOG_INFO("server.loading", "Building items rarity cache...");

    QueryResult result = WorldDatabase.Query(
        "SELECT item, MAX(q.chance) AS max_chance FROM ( "
        // <-- creature
        "SELECT lt.item, "
        "    AVG(CASE "
        "        WHEN lt.GroupId = 0 THEN lt.Chance "
        "        WHEN lt.Chance > 0  THEN lt.Chance "
        "        ELSE IFNULL(100 - lt.group_sum, 100) / NULLIF(lt.group_zero, 0) "
        "    END) AS chance "
        "FROM ( "
        "    SELECT *, "
        "        SUM(CASE WHEN Chance > 0 THEN Chance ELSE 0 END) OVER (PARTITION BY entry, GroupId) AS group_sum, "
        "        SUM(CASE WHEN Chance = 0 THEN 1 ELSE 0 END)      OVER (PARTITION BY entry, GroupId) AS group_zero "
        "    FROM creature_loot_template WHERE item != 0) lt "
        "JOIN creature_template ct ON ct.LootId = lt.entry "
        "JOIN creature c ON c.id = ct.entry "
        "GROUP BY lt.item "
        "UNION ALL "
        // <-- gameobject
        "SELECT lt.item, "
        "    AVG(CASE "
        "        WHEN lt.GroupId = 0 THEN lt.Chance "
        "        WHEN lt.Chance > 0  THEN lt.Chance "
        "        ELSE IFNULL(100 - lt.group_sum, 100) / NULLIF(lt.group_zero, 0) "
        "    END) AS chance "
        "FROM (SELECT *, "
        "        SUM(CASE WHEN Chance > 0 THEN Chance ELSE 0 END) OVER (PARTITION BY entry, GroupId) AS group_sum, "
        "        SUM(CASE WHEN Chance = 0 THEN 1 ELSE 0 END)      OVER (PARTITION BY entry, GroupId) AS group_zero "
        "    FROM gameobject_loot_template WHERE item != 0) lt "
        "JOIN gameobject_template ct ON ct.data1 = lt.entry "
        "JOIN gameobject c ON c.id = ct.entry "
        "GROUP BY lt.item "
        "UNION ALL "
        // <-- disenchant
        "SELECT lt.item, "
        "    AVG(CASE "
        "        WHEN lt.GroupId = 0 THEN lt.Chance "
        "        WHEN lt.Chance > 0  THEN lt.Chance "
        "        ELSE IFNULL(100 - lt.group_sum, 100) / NULLIF(lt.group_zero, 0) "
        "    END) AS chance "
        "FROM (SELECT *, "
        "        SUM(CASE WHEN Chance > 0 THEN Chance ELSE 0 END) OVER (PARTITION BY entry, GroupId) AS group_sum, "
        "        SUM(CASE WHEN Chance = 0 THEN 1 ELSE 0 END)      OVER (PARTITION BY entry, GroupId) AS group_zero "
        "    FROM disenchant_loot_template WHERE item != 0) lt "
        "JOIN item_template ct ON ct.DisenchantID = lt.entry "
        "GROUP BY lt.item "
        "UNION ALL "
        // <-- fishing
        "SELECT lt.item, "
        "    AVG(CASE "
        "        WHEN lt.GroupId = 0 THEN lt.Chance "
        "        WHEN lt.Chance > 0  THEN lt.Chance "
        "        ELSE IFNULL(100 - lt.group_sum, 100) / NULLIF(lt.group_zero, 0) "
        "    END) AS chance "
        "FROM (SELECT *, "
        "        SUM(CASE WHEN Chance > 0 THEN Chance ELSE 0 END) OVER (PARTITION BY entry, GroupId) AS group_sum, "
        "        SUM(CASE WHEN Chance = 0 THEN 1 ELSE 0 END)      OVER (PARTITION BY entry, GroupId) AS group_zero "
        "    FROM fishing_loot_template WHERE item != 0) lt "
        "GROUP BY lt.item "
        "UNION ALL "
        // <-- skinning
        "SELECT lt.item, "
        "    AVG(CASE "
        "        WHEN lt.GroupId = 0 THEN lt.Chance "
        "        WHEN lt.Chance > 0  THEN lt.Chance "
        "        ELSE IFNULL(100 - lt.group_sum, 100) * IFNULL(1.0 / NULLIF(lt.group_zero, 0), 1) "
        "    END) AS chance "
        "FROM (SELECT *, "
        "       SUM(CASE WHEN Chance > 0 THEN Chance ELSE 0 END) OVER (PARTITION BY entry, GroupId) AS group_sum, "
        "       SUM(CASE WHEN Chance = 0 THEN 1 ELSE 0 END)      OVER (PARTITION BY entry, GroupId) AS group_zero "
        "   FROM skinning_loot_template WHERE item != 0) lt "
        "JOIN creature_template ct ON ct.skinloot = lt.entry "
        "JOIN creature c ON c.id = ct.entry "
        "GROUP BY lt.item) q GROUP BY item HAVING max_chance > 0.01 ORDER BY item");

    if (!result)
    {
        LOG_WARN("server.loading", ">> Cached 0 rarity entries. SQL query result is empty!");
        LOG_INFO("server.loading", " ");
        return;
    }

    PlayerbotsDatabaseTransaction trans = PlayerbotsDatabase.BeginTransaction();

    do
    {
        Field* fields = result->Fetch();
        uint32 itemId = fields[0].Get<uint32>();
        float  rarity = fields[1].Get<float>();

        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemId);
        if (!proto)
            continue;

        // skip poor, legendary, artifact and heirloom quality
        // NOTE: There are only 5 items with loot source and above Epic quality:
        //       Warglaive of Azzinoth (2), Bindings of the Windseeker (2), and
        //       Shadowfrost Shard. The last two are quest-related items.
        if (proto->Quality < ITEM_QUALITY_NORMAL || proto->Quality > ITEM_QUALITY_EPIC)
            continue;

        // skip items that fail basic validatoin (level, duration, flags, etc.)
        if (!IsValidItem(proto))
            continue;

        rarityCache[itemId] = rarity;

        PlayerbotsDatabasePreparedStatement* stmt =
            PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_INS_RARITY_CACHE);
        stmt->SetData(0, itemId);
        stmt->SetData(1, rarity);
        trans->Append(stmt);
    } while (result->NextRow());

    PlayerbotsDatabase.CommitTransaction(trans);

    LOG_INFO("server.loading", ">> Cached total {} rarity entries in {} ms", rarityCache.size(),
             GetMSTimeDiffToNow(oldMSTime));
    LOG_INFO("server.loading", " ");
}

void RandomItemMgr::DebugCacheRandomItem()
{
    // NOTE: Not sure if anyone ever used this data, because it produces a huge
    //       amount of output to the file/console. It might be better to create
    //       separate command that shows the cache contents on demand.

    if (!sLog->ShouldLog("playerbots", LogLevel::LOG_LEVEL_DEBUG))
        return;

    uint32 const maxBucket = (DEFAULT_MAX_LEVEL - 1) / 10;

    for (uint32 bucket = 0; bucket <= maxBucket; ++bucket)
    {
        auto const bucketItr = randomItemCache.find(bucket);
        if (bucketItr == randomItemCache.end())
            continue;

        uint32 const minLevel = bucket * 10 + 1;
        uint32 const maxBucketLevel = std::min(minLevel + 9, static_cast<uint32>(DEFAULT_MAX_LEVEL));

        for (auto const& [type, items] : bucketItr->second)
        {
            LOG_DEBUG("playerbots", "    Bucket {} (levels {}..{}) Type {} - {} random items cached",
                      bucket, minLevel, maxBucketLevel, type, items.size());

            for (uint32 const itemId : items)
            {
                ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemId);
                if (!proto)
                    continue;

                LOG_DEBUG("playerbots", "        [{}] {}", itemId, proto->Name1.c_str());
            }
        }
    }
}

void RandomItemMgr::AddItemStats(uint32 mod, uint8& sp, uint8& ap, uint8& tank)
{
    switch (mod)
    {
        case ITEM_MOD_HEALTH:
        case ITEM_MOD_STAMINA:
            ++sp; ++ap; ++tank;  // universal stats - benefit all roles
            break;
        case ITEM_MOD_AGILITY:
        case ITEM_MOD_STRENGTH:
            ++ap; ++tank;        // physical stats - no spellpower benefit
            break;
        case ITEM_MOD_MANA:
        case ITEM_MOD_INTELLECT:
        case ITEM_MOD_SPIRIT:
            ++sp;                // caster-only stats
            break;
        default:
            break;
    }
}

bool RandomItemMgr::CanUseItemStats(uint8 clazz, uint8 sp, uint8 ap, uint8 tank)
{
    switch (clazz)
    {
        case CLASS_MAGE:
        case CLASS_PRIEST:
        case CLASS_WARLOCK:
            // pure casters: must have sp, and sp must dominate
            if (!sp || ap > sp || tank > sp)
                return false;
            break;
        case CLASS_DEATH_KNIGHT:
        case CLASS_PALADIN:
        case CLASS_WARRIOR:
            // pure melee/tank: must have ap and tank, sp must not dominate
            if ((!ap && !tank) || sp > ap || sp > tank)
                return false;
            break;
        case CLASS_HUNTER:
        case CLASS_ROGUE:
            // physical DPS: must have ap, sp must not dominate
            if (!ap || sp > ap || sp > tank)
                return false;
            break;
        default:
            // CLASS_SHAMAN, CLASS_DRUID - hybrid classes, accept any item that
            // has at least one relevant stat
            break;
    }

    return sp || ap || tank;
}

bool RandomItemMgr::CanEquipItem(ItemTemplate const* proto, uint32 level) const
{
    if (!proto)
        return false;

    // skip items whose required level exceeds the bot's level
    if (proto->RequiredLevel && proto->RequiredLevel > level)
        return false;

    // skip use-bound and quest-bound items
    if (proto->Bonding > BIND_WHEN_EQUIPPED)
        return false;

    // skip items with no viable equip slot
    if (!GetViableSlots(static_cast<InventoryType>(proto->InventoryType)))
        return false;

    if (proto->Quality > ITEM_QUALITY_NORMAL)
    {
        uint32 requiredLevel = proto->RequiredLevel;
        if (!requiredLevel)
            requiredLevel = level;

        uint32 delta = 2;
        if (level < 15)
            delta = 15;
        else if (level < 40)
            delta = 10;
        else if (level < 60)
            delta = 6;
        else
            delta = 9;

        // junk (poor/normal) - take anything that fits the slot; real gear should
        // match the level relevance window
        if (requiredLevel > level || (level >= delta && requiredLevel < level - delta))
            return false;
    }

    return true;
}

std::vector<EquipmentSlots> const* RandomItemMgr::GetViableSlots(InventoryType invType) const
{
    auto it = viableSlots.find(invType);
    return it != viableSlots.end() ? &it->second : nullptr;
}

uint32 RandomItemMgr::NormalizeLevel(uint32 level) const
{
    uint32 const levelCap = std::min(sPlayerbotAIConfig.RandomBotMaxLevel,
                                     static_cast<uint32>(DEFAULT_MAX_LEVEL));
    return std::min(level, levelCap);
}
