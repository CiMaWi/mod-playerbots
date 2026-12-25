/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_STATSWEIGHTCALCULATOR_H
#define PLAYERBOTS_STATSWEIGHTCALCULATOR_H

#include <span>

#include "Item.h"
#include "Player.h"
#include "StatsCollector.h"

#define ITEM_SUBCLASS_MASK_SINGLE_HAND                                                                        \
    ((1 << ITEM_SUBCLASS_WEAPON_AXE) | (1 << ITEM_SUBCLASS_WEAPON_MACE) | (1 << ITEM_SUBCLASS_WEAPON_SWORD) | \
     (1 << ITEM_SUBCLASS_WEAPON_DAGGER) | (1 << ITEM_SUBCLASS_WEAPON_FIST))

enum StatsOverflowThreshold
{
    SPELL_HIT_OVERFLOW = 14,
    MELEE_HIT_OVERFLOW = 8,
    RANGED_HIT_OVERFLOW = 8,
    EXPERTISE_OVERFLOW = 26,
    DEFENSE_OVERFLOW = 140,
    ARMOR_PENETRATION_OVERFLOW = 100
};

// What is on an owned piece beyond its template (item-use WI22a, WI.17): the permanent enchant, the gems in its sockets
// and whether every socket holds a gem of a fitting colour. Empty for a piece nobody owns yet (a vendor's, a loot
// table's, a reward): its template is all it is
struct PieceEnchants
{
    uint32 permanent = 0;
    std::array<uint32, MAX_GEM_SOCKETS> gems{};
    // WI22d: the share of each gem the score counts, a meta gem's by its condition (GemReader::SharesOf, the gem
    // rule's GemRules::Activation), 1 for every other
    std::array<float, MAX_GEM_SOCKETS> shares{1.0f, 1.0f, 1.0f};
    bool gemsFit = false;

    static PieceEnchants Of(Item const* item);
    bool Any() const;
};

class StatsWeightCalculator
{
public:
    StatsWeightCalculator(Player* player);
    void Reset();
    // The template's score: for an item nobody owns yet, or a compare that sees no piece
    float CalculateItem(uint32 itemId, int32 randomPropertyId = 0, int32 slot = -1);
    // The piece as it is (PieceWorthRules.h): the template, its permanent enchant, the gems in its sockets and the
    // socket bonus when they activate it; a piece with nothing on it scores as CalculateItem
    float CalculatePiece(Item const* item, int32 slot = -1);
    float CalculatePiece(uint32 itemId, int32 randomPropertyId, PieceEnchants const& on, int32 slot = -1);
    float CalculateEnchant(uint32 enchantId, uint32 weaponDelay = 0, bool isRanged = false);
    // The same for a permanent enchant in the place of `replaced` (0: none): what the rest of the counted gear has of
    // the penetration goal already is worth nothing more
    float CalculateEnchantOver(uint32 enchantId, uint32 replaced, uint32 weaponDelay = 0, bool isRanged = false);
    int32 PickBestRandomPropertyId(uint32 itemId);

    void SetOverflowPenalty(bool apply) { enable_overflow_penalty_ = apply; }
    void SetItemSetBonus(bool apply) { enable_item_set_bonus_ = apply; }
    void SetPvpSpec(bool isPvp) { pvpSpec_ = isPvp; }
    // Arena ladder VL24: the spell penetration a caster's PvP set should reach, the largest resistance buffs of its
    // level together; above it the stat is worth nothing. 0 for every other spec and without PvP weights
    float PenetrationGoal() const;
    // What each point is worth up to the goal
    float PenetrationWorth() const;
    // The gear whose enchants and gems are picked: its penetration counts towards the goal. Nothing counted (the
    // default): one item or enchant alone against the goal
    void CountPenetration(std::span<Item* const> pieces);
    // What the gems of the counted gear may add to its items and permanent enchants
    float GemPenetrationRoom() const { return std::max(PenetrationGoal() - gearPenetration_, 0.0f); }
    float PenetrationOf(uint32 enchantId);
    void SetExcludeResilience(bool exclude) { exclude_resilience_ = exclude; }
    // The setup for comparing an item with the worn one (the item usage and the bank's prediction): no set bonus, no
    // overflow penalty, PvP weights for a bot specced for PvP
    void SetUpForEquipCompare();

    // After CalculateItem: some stat of the item serves the spec, or none carries a weight (a plain white piece).
    // The upgrade rule wears an item scoring 0 or below into an empty slot only then.
    bool HasUsefulStat() const { return usefulStat_; }

    // Read access for diagnostics (e.g. the `calc` chat command)
    StatsCollector const* GetCollector() const { return collector_.get(); }
    float const* GetStatWeights() const { return stats_weights_; }

    private:
    void GenerateWeights(Player* player);
    void GenerateBasicWeights(Player* player);
    void GenerateAdditionalWeights(Player* player);

    void CalculateRandomProperty(int32 randomPropertyId, uint32 itemId);
    void CalculateItemSetMod(Player* player, ItemTemplate const* proto);
    void CollectItemSetBonus(Player* player, ItemTemplate const* proto, int32 slot,
                             std::array<float, STATS_TYPE_MAX>& setBonusStats);
    float Calculate(uint32 itemId, int32 randomPropertyId, int32 slot, PieceEnchants const* on);
    void CalculateSocketBonus(uint32 flatSockets);

    void CalculateItemTypePenalty(ItemTemplate const* proto);
    float ApplyPreferredSpecWeapons(ItemTemplate const* proto, int32 slot);

    bool NotBestArmorType(uint32 item_subclass_armor);

    void ApplyOverflowPenalty(Player* player);
    void ApplyWeightFinetune(Player* player);
    void LimitPenetration();
    void ApplyRacialWeaponBonus(ItemTemplate const* proto);

private:
    Player* player_;
    bool roleBySpec_;  // no role strategy to read: the role comes from the talents
    CollectorType type_;
    CollectorType hitOverflowType_;
    std::unique_ptr<StatsCollector> collector_;
    uint8 cls;
    uint8 lvl;
    int tab;
    uint8 spec_ = 0;  // the row of the weight table GenerateBasicWeights picked
    bool healSpec_;
    bool casterSpec_;
    bool enable_overflow_penalty_;
    bool enable_item_set_bonus_;

    float weight_;
    bool usefulStat_ = false;
    float stats_weights_[STATS_TYPE_MAX];
    bool pvpSpec_ = false;
    float gearPenetration_ = 0.0f;  // CountPenetration: items and permanent enchants
    float gemPenetration_ = 0.0f;
    float heldPenetration_ = 0.0f;  // what the enchant being scored adds to
    bool exclude_resilience_ = false;
};

#endif
