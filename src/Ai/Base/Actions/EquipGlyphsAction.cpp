/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "EquipGlyphsAction.h"
#include "AiObjectContext.h"
#include "DBCStores.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "Playerbots.h"
#include "SpellMgr.h"
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace
{
    // itemId -> GlyphInfo
    std::unordered_map<uint32, EquipGlyphsAction::GlyphInfo> s_GlyphCache;
}

void EquipGlyphsAction::BuildGlyphCache()
{
    // Filled once and then only read: bots on several map threads can run this at the same time
    static std::once_flag once;
    std::call_once(once, []()
    {
        ItemTemplateContainer const* store = sObjectMgr->GetItemTemplateStore();

        for (auto const& kv : *store)
        {
            uint32 itemId = kv.first;
            ItemTemplate const* proto = &kv.second;
            if (!proto || proto->Class != ITEM_CLASS_GLYPH)
                continue;

            // inspect item spell
            for (uint32 i = 0; i < MAX_ITEM_PROTO_SPELLS; ++i)
            {
                uint32 spellId = proto->Spells[i].SpellId;
                if (!spellId) continue;

                SpellInfo const* si = sSpellMgr->GetSpellInfo(spellId);
                if (!si)         continue;

                for (uint8 eff = 0; eff <= EFFECT_2; ++eff)
                {
                    if (si->Effects[eff].Effect != SPELL_EFFECT_APPLY_GLYPH)
                        continue;

                    uint32 glyphId = si->Effects[eff].MiscValue;
                    if (!glyphId) continue;

                    if (auto const* gp = sGlyphPropertiesStore.LookupEntry(glyphId))
                        s_GlyphCache[itemId] = {gp, proto};
                }
            }
        }
    });
}

EquipGlyphsAction::GlyphInfo const* EquipGlyphsAction::GetGlyphInfo(uint32 itemId)
{
    BuildGlyphCache();
    auto it = s_GlyphCache.find(itemId);
    return (it == s_GlyphCache.end()) ? nullptr : &it->second;
}

/// -----------------------------------------------------------------
///  Validation and collect
/// -----------------------------------------------------------------
bool EquipGlyphsAction::CollectGlyphs(std::vector<uint32> const& itemIds,
                                      std::vector<GlyphInfo const*>& out) const
{
    std::unordered_set<uint32> seen;

    for (uint32 itemId : itemIds)
    {
        if (!seen.insert(itemId).second)
            return false;                                 // double

        auto const* info = GetGlyphInfo(itemId);
        if (!info)                                        // no good glyph
            return false;

        // check class by AllowableClass
        if ((info->proto->AllowableClass & bot->getClassMask()) == 0)
            return false;

        out.push_back(info);
    }
    return out.size() <= 6 && !out.empty();
}

/// -----------------------------------------------------------------
///  Action
/// -----------------------------------------------------------------
bool EquipGlyphsAction::Execute(Event event)
{
    // 1) parse IDs
    std::vector<uint32> itemIds;
    std::istringstream iss(event.getParam());
    for (uint32 id; iss >> id; ) itemIds.push_back(id);

    std::vector<GlyphInfo const*> glyphs;
    if (!CollectGlyphs(itemIds, glyphs))
    {
        botAI->TellMaster("Usage: glyph equip <6 glyph item IDs> (3 major, 3 minor).");
        return false;
    }

    // 2) choose the first free and compatible socket for each glyph: a refusal changes nothing
    bool used[MAX_GLYPH_SLOT_INDEX] = {};
    std::vector<uint8> slots;
    for (auto const* g : glyphs)
    {
        uint8 slot = 0;
        for (; slot < MAX_GLYPH_SLOT_INDEX; ++slot)
        {
            auto const* gs = sGlyphSlotStore.LookupEntry(bot->GetGlyphSlot(slot));
            if (!used[slot] && gs && gs->TypeFlags == g->prop->TypeFlags)
                break;
        }

        if (slot == MAX_GLYPH_SLOT_INDEX)
        {
            botAI->TellMaster("Not enought empty sockets for all glyphs.");
            return false;
        }

        used[slot] = true;
        slots.push_back(slot);
    }

    // 3) every old effect goes before a new one comes: the same glyph may move to another socket
    for (uint8 slot : slots)
        if (auto const* old = sGlyphPropertiesStore.LookupEntry(bot->GetGlyph(slot)))
            bot->RemoveAurasDueToSpell(old->SpellId);

    for (std::size_t i = 0; i < slots.size(); ++i)
    {
        bot->CastSpell(bot, glyphs[i]->prop->SpellId, true);
        bot->SetGlyph(slots[i], glyphs[i]->prop->Id, true);
    }

    botAI->TellMaster("Glyphs updated.");

    // Flag for custom glyphs
    botAI->GetAiObjectContext()->GetValue<bool>("custom_glyphs")->Set(true);
    LOG_INFO("playerbots", "Custom Glyph Flag set to ON");

    return true;
}
