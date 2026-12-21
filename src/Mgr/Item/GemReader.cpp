/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GemReader.h"

#include <algorithm>

#include "DBCStores.h"
#include "Item.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "StatsWeightCalculator.h"

static_assert(MAX_GEM_SOCKETS == GemRules::SOCKETS, "GemRules.h counts the core's gem sockets");

namespace GemReader
{
namespace
{
// A piece's places only: the template's socket colours and the buckle's place (the first colourless template socket,
// WorldSession::HandleSocketOpcode)
GemRules::Piece PlacesOf(Item const* item)
{
    ItemTemplate const* proto = item->GetTemplate();
    GemRules::Piece piece;
    uint8 firstPrismatic = 0;
    while (firstPrismatic < MAX_GEM_SOCKETS && proto->Socket[firstPrismatic].Color)
        ++firstPrismatic;
    bool const hasPrismatic = item->GetEnchantmentId(PRISMATIC_ENCHANTMENT_SLOT) != 0;
    for (uint8 i = 0; i < MAX_GEM_SOCKETS; ++i)
    {
        piece.socket[i] = static_cast<uint8>(proto->Socket[i].Color);
        piece.prismatic[i] = hasPrismatic && i == firstPrismatic;
    }
    return piece;
}

// A gem the bot may put in: the item's own requirements (a jewelcrafter's gem) and its enchant's, which the core asks
// before it applies the enchant (Player::ApplyEnchantment)
bool Usable(Player* bot, ItemTemplate const* proto, uint32 enchantId)
{
    SpellItemEnchantmentEntry const* enchant = enchantId ? sSpellItemEnchantmentStore.LookupEntry(enchantId) : nullptr;
    if (!enchant || bot->CanUseItem(proto) != EQUIP_ERR_OK)
        return false;
    if (enchant->requiredSkill && bot->GetSkillValue(enchant->requiredSkill) < enchant->requiredSkillValue)
        return false;
    return enchant->requiredLevel <= bot->GetLevel();
}

// The candidates' best piece; items null: the pick is not turned into gem items (the keep rule's question)
Socketing BestOf(Player* bot, std::vector<GemRules::Gem> const& candidates,
                 std::vector<std::vector<Item*>> const* items, StatsWeightCalculator& calculator)
{
    Socketing best;
    if (candidates.empty())
        return best;
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
    {
        Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        if (!item || item->IsBroken() || !item->HasSocket())
            continue;
        GemRules::Pick const pick =
            GemRules::Choose(PieceOf(item, calculator), BodyOf(bot, slot, &calculator), candidates);
        if (!pick.Any() || pick.gain <= best.gain)
            continue;
        best = Socketing();
        best.piece = item;
        best.slot = slot;
        best.gain = pick.gain;
        if (!items)
            continue;
        std::vector<std::size_t> used(candidates.size(), 0);
        for (uint8 i = 0; i < MAX_GEM_SOCKETS; ++i)
        {
            int const c = pick.choice[i];
            if (c >= 0 && used[c] < (*items)[c].size())
                best.gems[i] = (*items)[c][used[c]++];
        }
    }
    return best;
}
}  // namespace

GemRules::Gem GemOf(ItemTemplate const* proto, uint32 enchantId, StatsWeightCalculator* calculator)
{
    GemRules::Gem gem;
    GemPropertiesEntry const* properties = proto ? sGemPropertiesStore.LookupEntry(proto->GemProperties) : nullptr;
    SpellItemEnchantmentEntry const* enchant = enchantId ? sSpellItemEnchantmentStore.LookupEntry(enchantId) : nullptr;
    if (!properties || !enchant)
        return gem;

    gem.entry = proto->ItemId;
    gem.enchant = enchantId;
    gem.colour = static_cast<uint8>(properties->color);
    gem.score = calculator ? calculator->CalculateEnchant(enchantId) : 0.0f;
    gem.unique = proto->HasFlag(ITEM_FLAG_UNIQUE_EQUIPPABLE);
    if (ItemLimitCategoryEntry const* limit =
            proto->ItemLimitCategory ? sItemLimitCategoryStore.LookupEntry(proto->ItemLimitCategory) : nullptr)
    {
        gem.limitCategory = proto->ItemLimitCategory;
        gem.limitMax = limit->maxCount;
    }
    if (SpellItemEnchantmentConditionEntry const* condition =
            enchant->EnchantmentCondition
                ? sSpellItemEnchantmentConditionStore.LookupEntry(enchant->EnchantmentCondition)
                : nullptr)
    {
        gem.conditionId = enchant->EnchantmentCondition;
        for (size_t i = 0; i < GemRules::CONDITION_ROWS; ++i)
            gem.condition[i] = {condition->Color[i], condition->Comparator[i], condition->CompareColor[i],
                                condition->Value[i]};
    }
    return gem;
}

GemRules::Gem GemOfEnchant(uint32 enchantId, StatsWeightCalculator* calculator)
{
    SpellItemEnchantmentEntry const* enchant = enchantId ? sSpellItemEnchantmentStore.LookupEntry(enchantId) : nullptr;
    if (!enchant || !enchant->GemID)
        return GemRules::Gem();
    return GemOf(sObjectMgr->GetItemTemplate(enchant->GemID), enchantId, calculator);
}

GemRules::Body BodyOf(Player* bot, uint8 exceptSlot, StatsWeightCalculator* calculator)
{
    GemRules::Body body;
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
    {
        Item* item = slot == exceptSlot ? nullptr : bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        if (!item || item->IsBroken() || !item->HasSocket())
            continue;
        for (uint32 enchantSlot = SOCK_ENCHANTMENT_SLOT; enchantSlot <= PRISMATIC_ENCHANTMENT_SLOT; ++enchantSlot)
            if (enchantSlot != BONUS_ENCHANTMENT_SLOT)
                GemRules::Wear(body, GemOfEnchant(item->GetEnchantmentId(EnchantmentSlot(enchantSlot)), calculator));
    }
    return body;
}

GemRules::Piece PieceOf(Item const* item, StatsWeightCalculator& calculator)
{
    ItemTemplate const* proto = item->GetTemplate();
    GemRules::Piece piece = PlacesOf(item);
    for (uint8 i = 0; i < MAX_GEM_SOCKETS; ++i)
        piece.gem[i] = GemOfEnchant(item->GetEnchantmentId(EnchantmentSlot(SOCK_ENCHANTMENT_SLOT + i)), &calculator);
    piece.bonus = proto->socketBonus ? calculator.CalculateEnchant(proto->socketBonus) : 0.0f;
    PieceEnchants bare;
    bare.permanent = item->GetEnchantmentId(PERM_ENCHANTMENT_SLOT);
    piece.stats =
        GemRules::StatsOf(calculator.CalculatePiece(item->GetEntry(), item->GetItemRandomPropertyId(), bare), piece);
    return piece;
}

Shares SharesOf(Item const* item, std::array<uint32, GemRules::SOCKETS> const& gemEnchants)
{
    Shares shares;
    shares.fill(1.0f);
    GemRules::Gems gems;
    bool meta = false;
    for (size_t i = 0; i < GemRules::SOCKETS; ++i)
    {
        gems[i] = GemOfEnchant(gemEnchants[i], nullptr);
        meta = meta || gems[i].conditionId;
    }
    Player* owner = meta && item ? item->GetOwner() : nullptr;
    if (!owner)
        return shares;
    uint8 const slot =
        item->IsEquipped() ? item->GetSlot() : owner->FindEquipSlot(item->GetTemplate(), NULL_SLOT, true);
    GemRules::Counts const counts = GemRules::CountsWith(BodyOf(owner, slot, nullptr), gems);
    for (size_t i = 0; i < GemRules::SOCKETS; ++i)
        if (gems[i].conditionId)
            shares[i] = GemRules::Activation(gems[i], counts);
    return shares;
}

Held HeldOf(Player* bot, std::vector<Item*> const& gems, StatsWeightCalculator& calculator)
{
    Held held;
    for (Item* item : gems)
    {
        ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
        GemPropertiesEntry const* properties = proto ? sGemPropertiesStore.LookupEntry(proto->GemProperties) : nullptr;
        if (!properties || !Usable(bot, proto, properties->spellitemenchantement))
            continue;
        auto const same = std::find_if(held.candidates.begin(), held.candidates.end(),
                                       [proto](GemRules::Gem const& gem) { return gem.entry == proto->ItemId; });
        // a socket takes one gem item of a request (the handler refuses one guid twice): a stack counts once
        if (same != held.candidates.end())
        {
            std::size_t const c = static_cast<std::size_t>(same - held.candidates.begin());
            ++same->held;
            held.items[c].push_back(item);
            continue;
        }
        GemRules::Gem gem = GemOf(proto, properties->spellitemenchantement, &calculator);
        if (!gem.entry)
            continue;
        gem.held = 1;
        held.candidates.push_back(gem);
        held.items.push_back({item});
    }
    return held;
}

Socketing Best(Player* bot, Held const& held, StatsWeightCalculator& calculator)
{
    return BestOf(bot, held.candidates, &held.items, calculator);
}

bool FitsWorn(Player* bot, GemRules::Gem const& gem)
{
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
    {
        Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        if (!item || item->IsBroken() || !item->HasSocket())
            continue;
        GemRules::Piece const piece = PlacesOf(item);
        for (size_t i = 0; i < GemRules::SOCKETS; ++i)
            if ((piece.socket[i] || piece.prismatic[i]) && GemRules::Fits(piece, i, gem))
                return true;
    }
    return false;
}

bool WouldSocket(Player* bot, ItemTemplate const* proto)
{
    GemPropertiesEntry const* properties = bot && proto && proto->Class == ITEM_CLASS_GEM
                                               ? sGemPropertiesStore.LookupEntry(proto->GemProperties)
                                               : nullptr;
    if (!properties || !Usable(bot, proto, properties->spellitemenchantement))
        return false;
    StatsWeightCalculator calculator(bot);
    calculator.SetUpForEquipCompare();
    GemRules::Gem gem = GemOf(proto, properties->spellitemenchantement, &calculator);
    if (!gem.entry || !FitsWorn(bot, gem))
        return false;
    gem.held = 1;
    return BestOf(bot, {gem}, nullptr, calculator).piece != nullptr;
}
}  // namespace GemReader
