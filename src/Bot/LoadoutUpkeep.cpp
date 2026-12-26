/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "LoadoutUpkeep.h"

#include <memory>

#include "DBCStores.h"
#include "EnchantPieces.h"
#include "Item.h"
#include "ItemUse.h"
#include "LoadoutStore.h"
#include "LoadoutStoreRules.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotOperation.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "ThreadCheck.h"

namespace Loadout
{
namespace
{
using ItemUse::Cause;

void TakeOne(Player* bot, Item* item)
{
    uint32 count = 1;
    bot->DestroyItemCount(item, count, true);
}

// The scroll's enchant or added socket, by Spell::CheckItems' and EffectEnchantItemPerm's rules
Cause Enchant(Player* bot, Item* piece, Item* scroll, uint32& spell)
{
    if (!scroll)
        return Cause::NoItem;
    spell = EnchantPieces::ScrollSpellOf(scroll->GetTemplate());
    SpellInfo const* info = spell ? sSpellMgr->GetSpellInfo(spell) : nullptr;
    if (!info || !piece->IsFitToSpellRequirements(info) || bot->CanUseItem(scroll) != EQUIP_ERR_OK)
        return Cause::BadTarget;
    uint32 const enchantId = EnchantPieces::PermanentEnchantOf(spell);
    EnchantRules::Enchant const enchant = EnchantPieces::EnchantOf(info, enchantId);
    EnchantmentSlot const slot = EnchantmentSlot(enchant.slot);
    ItemTemplate const* proto = piece->GetTemplate();
    uint32 const level = proto->RequiredLevel ? proto->RequiredLevel : proto->ItemLevel;
    uint32 const present = piece->GetEnchantmentId(slot);
    if ((!enchant.anyLevel && level < enchant.baseLevel) || present == enchantId ||
        (present && slot == PRISMATIC_ENCHANTMENT_SLOT))
        return Cause::BadTarget;

    piece->SetEnchantment(slot, enchantId, 0, 0, bot->GetGUID());
    TakeOne(bot, scroll);
    return Cause::None;
}

// The gems into their sockets and the socket bonus, by WorldSession::HandleSocketOpcode's rules; the limits of unique
// gems are the gem rule's (GemRules::Choose), which picked them
Cause Socket(Player* bot, Item* piece, std::array<ObjectGuid, 3> const& gems)
{
    static_assert(MAX_GEM_SOCKETS == 3, "SetUpgrade names one gem per socket");
    ItemTemplate const* proto = piece->GetTemplate();
    uint8 firstPrismatic = 0;
    while (firstPrismatic < MAX_GEM_SOCKETS && proto->Socket[firstPrismatic].Color)
        ++firstPrismatic;
    std::array<Item*, MAX_GEM_SOCKETS> items{};
    std::array<uint32, MAX_GEM_SOCKETS> enchants{};
    for (uint8 i = 0; i < MAX_GEM_SOCKETS; ++i)
    {
        if (!gems[i])
            continue;
        items[i] = bot->GetItemByGuid(gems[i]);
        if (!items[i])
            return Cause::NoItem;
        for (uint8 j = 0; j < i; ++j)
            if (items[j] == items[i])
                return Cause::BadTarget;
        GemPropertiesEntry const* properties = sGemPropertiesStore.LookupEntry(items[i]->GetTemplate()->GemProperties);
        uint32 const colour = proto->Socket[i].Color;
        if (!properties || !properties->spellitemenchantement ||
            (!colour && (!piece->GetEnchantmentId(PRISMATIC_ENCHANTMENT_SLOT) || i != firstPrismatic)) ||
            (colour == SOCKET_COLOR_META) != (properties->color == SOCKET_COLOR_META))
            return Cause::BadTarget;
        enchants[i] = properties->spellitemenchantement;
    }

    for (uint8 i = 0; i < MAX_GEM_SOCKETS; ++i)
        if (items[i])
        {
            piece->SetEnchantment(EnchantmentSlot(SOCK_ENCHANTMENT_SLOT + i), enchants[i], 0, 0, bot->GetGUID());
            TakeOne(bot, items[i]);
        }
    piece->SetEnchantment(BONUS_ENCHANTMENT_SLOT, piece->GemsFitSockets() ? proto->socketBonus : 0, 0, 0,
                          bot->GetGUID());
    return Cause::None;
}

class SetUpgradeOperation : public PlayerbotOperation
{
public:
    SetUpgradeOperation(ObjectGuid botGuid, SetUpgrade const& upgrade) : m_botGuid(botGuid), m_upgrade(upgrade) {}

    bool Execute() override
    {
        PLAYERBOT_CHECK_WORLD_THREAD("Loadout::SetUpgrade");
        Player* bot = ObjectAccessor::FindConnectedPlayer(m_botGuid);
        if (!bot || !bot->IsInWorld())
            return false;

        Item* first = m_upgrade.scroll ? bot->GetItemByGuid(m_upgrade.scroll) : nullptr;
        for (ObjectGuid const& gem : m_upgrade.gems)
            if (!first && gem)
                first = bot->GetItemByGuid(gem);
        uint32 const entry = first ? first->GetEntry() : 0;  // before the item is used up
        uint32 spell = 0;
        // Gone: the set was put on, or the piece replaced, since the pick
        Item* piece = LoadoutStore::StoredItem(bot, LoadoutStoreRules::PVP_SET, m_upgrade.key);
        Cause cause = Cause::NoTarget;
        if (piece && piece->GetGUID().GetCounter() == m_upgrade.pieceGuid)
            cause = m_upgrade.scroll ? Enchant(bot, piece, first, spell) : Socket(bot, piece, m_upgrade.gems);
        if (cause == Cause::None)
        {
            // as the handlers do; the item is the bot's own and soulbound, and no longer returnable to the vendor
            piece->SetNotRefundable(bot);
            piece->ClearSoulboundTradeable(bot);
            LoadoutStore::SaveItem(bot, LoadoutStoreRules::PVP_SET, m_upgrade.key);
        }
        ItemUse::NoteStoredUse(bot, ItemUse::Caller::Buff, cause, entry, spell);
        return cause == Cause::None;
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }

    std::string GetName() const override { return "LoadoutSetUpgrade"; }

    bool IsValid() const override { return ObjectAccessor::FindConnectedPlayer(m_botGuid) != nullptr; }

private:
    ObjectGuid m_botGuid;
    SetUpgrade m_upgrade;
};
}  // namespace

void QueueSetUpgrade(Player* bot, SetUpgrade const& upgrade)
{
    PlayerbotWorldThreadProcessor::instance().QueueOperation(
        std::make_unique<SetUpgradeOperation>(bot->GetGUID(), upgrade));
}
}  // namespace Loadout
