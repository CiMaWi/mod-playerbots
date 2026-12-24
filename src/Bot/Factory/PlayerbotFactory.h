/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PLAYERBOTFACTORY_H
#define PLAYERBOTS_PLAYERBOTFACTORY_H

#include "InventoryAction.h"
#include "LoadoutRules.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include <array>
#include <string>
#include <utility>

class Item;
class StatsWeightCalculator;

namespace Trainer
{
    class Trainer;
    struct Spell;
}

struct ItemTemplate;

struct EnchantTemplate
{
    uint8 ClassId;
    uint8 SpecId;
    uint32 SpellId;
    uint8 SlotId;
};

typedef std::vector<EnchantTemplate> EnchantContainer;

// TODO: more spec/role
/* classid+talenttree
enum spec : uint8
{
    WARRIOR ARMS = 10,
    WARRIOR FURY = 11,
    WARRIOR PROT = 12,
    ROLE_HEALER = 1,
    ROLE_MDPS = 2,
    ROLE_CDPS = 3,
};
*/

/*enum roles : uint8
{
    ROLE_TANK   = 0,
    ROLE_HEALER = 1,
    ROLE_MDPS   = 2,
    ROLE_CDPS   = 3
};*/

class PlayerbotFactory
{
public:
    PlayerbotFactory(Player* bot, uint32 level, uint32 itemQuality = 0, uint32 gearScoreLimit = 0);

    static ObjectGuid GetRandomBot();
    static void Init();
    // Only because mod-ale (upstream) binds it: the factory puts no bot into a guild (the guild book does)
    void InitGuild() {}
    void Refresh();
    void Randomize(bool incremental);
    static std::list<uint32> classQuestIds;
    void ClearEverything();
    void InitSkills();
    // The professions, their skill and their tools (InitSkills ends with them), a handout of the kind Profession: only
    // a bot granted the kind gets them (professions WR5), with one HonestyProfession row of the source
    void InitProfessionSkills(char const* source = "factory_professions");

    static uint32 tradeSkills[];
    static float CalculateEnchantScore(uint32 enchant_id, Player* bot);
    // The talents of the bot's spec, which it returns: a creation draws it, a random bot's level-up follows its stored
    // spec (GP45); a random bot's draw or change is stored as "specNo"
    uint32 InitTalentsTree(bool incremental = false, bool use_template = true, bool reset = false);
    static void InitTalentsBySpecNo(Player* bot, int specNo, bool reset);
    // The premade link spec specNo of the class follows at a level under the server's cap (TalentEraRules::LinkLevel),
    // empty when it has none: the one link creation, level-up and the era reset learn (global progression GP45)
    static std::vector<std::vector<uint32>> const& CapLink(uint32 cls, uint32 specNo, uint32 level);
    // The tab that link spends most in (its first step's), -1 without a link
    static int32 CapLinkTree(uint32 cls, uint32 specNo, uint32 level);
    // The 1-based "pvp" premade paired with the PvE premade specNo (0-based) of a class (LoadoutRules::PairPvpSpec),
    // 0 when the class has none; the seed is the bot's guid, so the pick stays the same
    static uint32 PairedPvpSpecNo(uint32 cls, uint32 specNo, uint32 seed);
    // Loadouts WLO2: a random bot's talent groups at its login (and `loadout reset`): the second group set up when due
    // (WLO1b), then the reset rule per group (LoadoutRules::ResetOf: the group's stamp against the build it should have
    // now; GP45's era reset folded in): a group to reset is reset alone, free, with one respec row of its reason (no
    // honesty row, no upkeep grant). Nothing for another bot; returns each group's step
    std::array<LoadoutRules::GroupReset, 2> CheckTalentGroups();
    // The stamp of the build premade specNo (0-based) is under the server's cap: premade, cap, hash of its cap link
    static LoadoutRules::Stamp BuildStamp(Player* bot, uint32 specNo);
    // A random bot's group learns premade specNo's cap link with spentBefore ranks in it: from a cleared group (0) the
    // learned build's stamp is written, else the group keeps its stamp (LoadoutRules::StampAfterLearn)
    static void StampGroup(Player* bot, uint8 group, uint32 specNo, uint32 spentBefore);
    // The ranks pass of a random bot, which ends every path that sets talents: the core drops the trained ranks with a
    // talent and teaches rank 1 with it, so the highest rank a class trainer teaches at the bot's level of each spell
    // its talents teach is learned (only those spells; the trainer's other spells stay the upkeep's)
    void LearnTalentSpellRanks();
    // Per ranked spell the active group's talents teach: (its rank 1, the highest rank a class trainer teaches at the
    // bot's level); a spell with no trainer rank above 1 at that level is not listed
    std::vector<std::pair<uint32, uint32>> TalentSpellTopRanks();
    // Loadouts WLO1b: a random bot's second talent group (index 1), its count granted (UpdateSpecCount(2), no trainer
    // spell, no level rule). setup (creation, first login, the fixture): the group is cleared and learns its premade's
    // cap link and glyphs in one activate/learn/activate-back cycle that ends with group 1 active; else (level-up) the
    // link is learned on into the inactive group (LearnCapLinkInto). Nothing for another bot, nothing while group 2 is
    // the active one. The glyphs are InitGlyphs' (none for a bot that keeps its possessions, but for the fixture's).
    // False when not done
    bool InitSecondTalentGroup(bool setup, bool fixture = false);
    // The 0-based premade a random bot's talent group learns (LoadoutRules::GroupSpecNo); the pairing is stored when
    // missing (store) or only computed
    static uint32 GroupSpecNo(Player* bot, uint8 group, bool store);
    // The ranks a talent group holds per talent tab; returns their sum
    static uint32 GroupTreePoints(Player* bot, uint8 group, uint32 (&points)[3]);
    // The cap link of specNo learned into a group: the active one by LearnCapLink, another by Player::addTalent with
    // the group's mask (no aura, no activation), up to the group's points (CalculateTalentsPoints minus its ranks)
    static void LearnCapLinkInto(Player* bot, uint8 group, uint32 specNo);
    static void InitTalentsByParsedSpecLink(Player* bot, std::vector<std::vector<uint32>> parsedSpecLink, bool reset);
    void InitAvailableSpells();
    static bool IsTrainerSpellAllowedForBot(Player* bot, Trainer::Trainer const* trainer,
                                             Trainer::Spell const* trainerSpell);
    void InitClassSpells();
    void InitSpecialSpells();
    void InitEquipment(bool incremental, bool second_chance = false);
    void InitPet();
    void InitAmmo();
    static uint32 CalcMixedGearScore(uint32 gs, uint32 quality);
    static void DestroyEquippedGear(Player* bot);
    static void AutoGear(Player* bot, uint32 itemQuality, uint32 ilvl, bool incremental, bool secondChance = false,
                        bool applyFinishers = true);
    void InitPetTalents();
    void CleanupConsumables();
    void InitReagents();
    void InitConsumables();
    void InitPotions();
    // Free glyphs for the active group, into every slot (increment: the empty ones only). A bot that keeps its
    // possessions gets the open slots and none (UpkeepKind::Glyph): it buys its glyphs. fixture: a test's bot gets them
    // whatever it is
    void InitGlyphs(bool increment = false, bool fixture = false);
    void InitFood();
    // One mount of each type the bot's level and riding skill allow that it has none of; returns the mounts learned
    uint32 InitMounts(char const* source = "factory_mount");
    void InitBags(bool destroyOld = true);
    // A persistent bot's hearthstone and, above level 1, the history a player of its level plausibly has (WT.3).
    // Idempotent by state; logs what it changed and returns true when it changed anything.
    bool ApplyStartingHistory();
    // Every worn piece's best enchant and gems by the active spec's PvE weights (EnchantAndGem)
    void ApplyEnchantAndGemsNew(bool destroyOld = true);

    using Pieces = std::array<Item*, EQUIPMENT_SLOT_END>;  // a set by the slot each piece is worn in, null: none
    struct Upgrades
    {
        uint32 enchants = 0;  // the pieces that have the enchant picked for them
        uint32 gems = 0;      // the gems set
        uint32 inactive = 0;  // the set's gems whose condition does not hold (a meta gem)
    };
    // The one place that grants enchants and gems (arena ladder VL21): each piece of a set, worn or stored, gets the
    // best enchant and gems by the calculator's weights. The gems' colours, caps and conditions count over the set.
    // A piece that is not worn is only changed (Item::SetEnchantment queues it for its owner's save): the caller
    // takes it from the queue and saves it. World thread, or the bot's own map thread
    static Upgrades EnchantAndGem(Player* bot, Pieces const& pieces, StatsWeightCalculator& calculator);
    void InitInstanceQuests();
    void UnbindInstance();
    void InitKeyring();
    void InitReputation();
    void InitAttunementQuests();

private:
    enum class ProfessionSpecializationSpell : uint32
    {
        Weapon = 9787,
        Armor = 9788,
        Hammer = 17040,
        Axe = 17041,
        Sword = 17039,

        LearnWeapon = 9789,
        LearnArmor = 9790,
        LearnHammer = 39099,
        LearnAxe = 39098,
        LearnSword = 39097,

        Dragon = 10656,
        Elemental = 10658,
        Tribal = 10660,

        LearnDragon = 10657,
        LearnElemental = 10659,
        LearnTribal = 10661,

        Spellfire = 26797,
        Mooncloth = 26798,
        Shadoweave = 26801,

        Goblin = 20222,
        Gnomish = 20219,

        LearnGoblin = 20221,
        LearnGnomish = 20220,

        LearnSpellfire = 26796,
        LearnMooncloth = 26799,
        LearnShadoweave = 26800,

        Transmute = 28672,
        Elixir = 28677,
        Potion = 28675,

        LearnTransmute = 28674,
        LearnElixir = 28678,
        LearnPotion = 28676
    };

    void Prepare();
    // void InitSecondEquipmentSet();
    // void InitEquipmentNew(bool incremental);
    bool CanEquipItem(ItemTemplate const* proto);
    bool CanEquipUnseenItem(uint8 slot, uint16& dest, uint32 item);
    bool EquipHistoryBag(uint8 slot, uint32 itemId);
    static bool IsPrimaryTradeSkill(uint16 skillId);
    static bool IsSecondaryTradeSkill(uint16 skillId);
    static uint16 GetTrainerSpellTradeSkill(Trainer::Spell const* trainerSpell);
    static uint32 GetProfessionStarterSpell(uint16 skillId);
    static uint32 GetStoredOrRandomValue(Player* bot, std::string const& key, uint32 minValue, uint32 maxValue);
    static bool HasAnySpell(Player* bot, std::vector<uint32> const& spells);
    static bool LearnProfessionSpecialization(Player* bot,
                                             ProfessionSpecializationSpell knownSpell,
                                             ProfessionSpecializationSpell learnSpell);
    void InitTradeSkills();
    void InitTradeSpecializations();
    bool InitAlchemySpecialization();
    bool InitEngineeringSpecialization();
    bool InitLeatherworkingSpecialization();
    bool InitTailoringSpecialization();
    bool InitBlacksmithingSpecialization();
    void UpdateTradeSkills();
    void SetRandomSkill(uint16 id);
    void ClearSpells();
    void ClearSkills();
    void InitTalents(uint32 specNo);
    static void LearnCapLink(Player* bot, uint32 specNo);
    static uint32 SpecNoOfTree(Player* bot);
    void InitQuests(std::list<uint32>& questMap, bool withRewardItem = true);
    void ClearInventory();
    void ClearAllItems();
    void ResetQuests();

    bool CanEquipArmor(ItemTemplate const* proto);
    bool CanEquipWeapon(ItemTemplate const* proto);
    static void BuildCcBreakTrinketCache();
    uint8 GetPreferredArmorType(uint8 cls);
    void EnchantItem(Item* item);
    void AddItemStats(uint32 mod, uint8& sp, uint8& ap, uint8& tank);
    bool CheckItemStats(uint8 sp, uint8 ap, uint8 tank);
    void CancelAuras();
    bool IsDesiredReplacement(Item* item);
    void InitInventory();
    void InitInventoryTrade();
    void InitInventoryEquip();
    void InitInventorySkill();
    Item* StoreItem(uint32 itemId, uint32 count);
    uint32 ApplyProfessionHistory();
    uint32 TeachTrainerSpells(bool classes, bool tradeskills, std::vector<uint16> const& onlySkills);
    // The trainers (class and tradeskill) valid for the bot's class, cached per class
    std::vector<uint32> TrainerIds();
    // WLO2: a free reset of one talent group, only while group 1 is active: group 1 (index 0) relearns its premade's
    // cap link and the fill-in, group 2 is InitSecondTalentGroup's setup cycle; false when not done
    bool ResetGroup(uint8 group);
    void InitImmersive();
    static void AddPrevQuests(uint32 questId, std::list<uint32>& questIds);
    void LoadEnchantContainer();
    void ApplyEnchantTemplate();
    void ApplyEnchantTemplate(uint8 spec);
    std::vector<InventoryType> GetPossibleInventoryTypeListBySlot(EquipmentSlots slot);
    void IterateItems(IterateItemsVisitor* visitor, IterateItemsMask mask = ITERATE_ITEMS_IN_BAGS);
    void IterateItemsInBags(IterateItemsVisitor* visitor);
    void IterateItemsInEquip(IterateItemsVisitor* visitor);
    void IterateItemsInBank(IterateItemsVisitor* visitor);
    EnchantContainer::const_iterator GetEnchantContainerBegin() { return m_EnchantContainer.begin(); }
    EnchantContainer::const_iterator GetEnchantContainerEnd() { return m_EnchantContainer.end(); }
    uint32 level;
    uint32 itemQuality;
    uint32 gearScoreLimit;
    static std::list<uint32> specialQuestIds;
    static std::unordered_map<uint32, std::vector<uint32>> trainerIdCache;
    static std::vector<uint32> enchantSpellIdCache;
    static std::vector<uint32> enchantGemIdCache;
    static std::vector<uint32> ccBreakTrinketCache;

protected:
    EnchantContainer m_EnchantContainer;
    Player* bot;
    PlayerbotAI* botAI;
};

#endif
