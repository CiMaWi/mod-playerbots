/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "UseBuffsStrategy.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "AiObjectContext.h"
#include "Bag.h"
#include "BotTraitMgr.h"
#include "CheckMountStateAction.h"
#include "EnchantPieces.h"
#include "GemReader.h"
#include "GlyphReader.h"
#include "GlyphRules.h"
#include "Group.h"
#include "GuildOrderBoard.h"
#include "Item.h"
#include "ItemBotFacts.h"
#include "ItemBuffRules.h"
#include "ItemDemandRules.h"
#include "ItemUsable.h"
#include "ItemUse.h"
#include "ItemUseIndex.h"
#include "ItemUseKinds.h"
#include "ItemWorthRules.h"
#include "LoadoutUpkeep.h"
#include "Map.h"
#include "MountRules.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "QuestDef.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StatsWeightCalculator.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "UpkeepGear.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"
#include "WorldTravelConfig.h"

namespace
{
constexpr std::uint64_t FNV_OFFSET = 14695981039346656037ULL;
constexpr std::uint64_t FNV_PRIME = 1099511628211ULL;

void Mix(std::uint64_t& hash, std::uint64_t value)
{
    hash ^= value;
    hash *= FNV_PRIME;
}

using ItemUse::CoatingStats;
using ItemUse::InControl;
using ItemUse::ItemsOf;
using ItemUse::PoisonKindOf;
using ItemUse::PoisonKindOfEnchant;
using ItemUse::RoleOf;
using ItemUse::ViewOfWeapon;
using ItemUse::WeightsOf;

// What is ahead (WI8a Q5), O(1): the console's test value, else the live signals: a match the bot is in, a
// battleground (not an arena) it is queued for, an instance (a dungeon or a raid) the bot is in, a group with another
// member. An elite has no live signal (no index knows a quest objective's rank): only the console sets it
ItemUse::Ahead AheadOf(PlayerbotAI* botAI, Player* bot)
{
    ItemUse::BotItems const* items = botAI->botItems.get();
    if (items && items->aheadTest < static_cast<std::uint8_t>(ItemUse::Ahead::Count))
        return static_cast<ItemUse::Ahead>(items->aheadTest);
    Map const* const map = bot->GetMap();
    Group const* const group = bot->GetGroup();
    return ItemUse::LiveAhead({.inBattleground = bot->InBattleground(),
                               .queued = bot->InBattlegroundQueue(),
                               .queuedForBattleground = bot->InBattlegroundQueue(true),
                               .inDungeon = map && map->IsDungeon(),
                               .inGroup = group && group->GetMembersCount() > 1});
}

// The bot stands in a battleground or an arena: a battleground it is only queued for is ahead too, so the way in is
// asked for itself
bool InMatch(Player* bot)
{
    Map const* map = bot->FindMap();
    return map && map->IsBattlegroundOrArena();
}

// What the bot holds of the buff slots' items and the long auras on it, read in one pass each
struct Holdings
{
    std::vector<ItemUse::UsableEntry> list;
    std::vector<ItemUse::Record> records;
    std::vector<std::uint32_t> auraGroups;
    std::vector<std::int32_t> auraAmounts;
    std::vector<std::uint32_t> companionGroups;  // EF4: of companions' auras that took a buff of the bot
    std::array<std::uint32_t, 2> coat{};  // WI8b: the temporary enchantment on the main and the off hand, 0: none
    std::vector<Item*> scrolls;           // WPC36b: the enchant scrolls in the bags (EnchantPieces::ScrollSpellOf)
    std::vector<Item*> gems;              // WI22d: the gems in the bags
    std::vector<Item*> glyphs;            // economy EC62b: the glyphs in the bags, one stack per entry
    std::vector<GlyphRules::HeldAnswer> glyphFor;  // per glyph, what it is for
    std::vector<std::uint32_t>
        worn;  // with a scroll or a gem held: the worn and stored pieces, their enchants and gems
    std::vector<ItemUse::BuffReach> reach;  // WI21b: per list entry, a group buff's reach (ReadReach)
    std::vector<std::pair<std::uint32_t, std::uint32_t>> questUnits;  // what the log's quests ask for: item, units
};

// The weapon slots a coating goes on, in order (the ranged slot's weapon is no melee weapon)
constexpr std::array<std::uint8_t, 2> COAT_SLOTS = {EQUIPMENT_SLOT_MAINHAND, EQUIPMENT_SLOT_OFFHAND};

// The items the quests in the log ask for, the ones ready to hand in too
void ReadQuestUnits(Player* bot, Holdings& held)
{
    for (std::uint16_t slot = 0; slot < bot->GetQuestLogSize(); ++slot)
        if (Quest const* quest = sObjectMgr->GetQuestTemplate(bot->GetQuestSlotQuestId(slot)))
            for (std::uint8_t i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
                if (quest->RequiredItemId[i])
                    held.questUnits.emplace_back(quest->RequiredItemId[i], quest->RequiredItemCount[i]);
}

// The bot holds no unit of the item beyond what its quests ask for
bool AllForQuests(Player const* bot, std::uint32_t entry, Holdings const& held)
{
    std::uint32_t wanted = 0;
    for (auto const& [item, units] : held.questUnits)
        if (item == entry)
            wanted += units;
    return wanted && bot->GetItemCount(entry) <= wanted;
}

void AddItem(Player* bot, Item* item, ItemUseIndex const& index, Holdings& held)
{
    ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
    if (!proto || Guilds::AllForOrders(bot, proto->ItemId) || AllForQuests(bot, proto->ItemId, held))
        return;
    // WI22b: scopes (class 7) and arcanums (class 12) are enchanting items too; the rest is consumables only
    if (EnchantPieces::ScrollSpellOf(proto))
        held.scrolls.push_back(item);
    if (proto->Class == ITEM_CLASS_GEM)
        held.gems.push_back(item);
    if (proto->Class == ITEM_CLASS_GLYPH && std::none_of(held.glyphs.begin(), held.glyphs.end(), [&](Item const* known)
                                                         { return known->GetEntry() == item->GetEntry(); }))
        // before the first answer (GlyphReader::Refresh, at the login) it is not held yet
        if (std::optional<GlyphRules::HeldAnswer> const answer = GlyphReader::AnswerOf(bot, item->GetEntry()))
        {
            held.glyphs.push_back(item);
            held.glyphFor.push_back(*answer);
        }
    if (proto->Class != ITEM_CLASS_CONSUMABLE)
        return;

    for (ItemUse::Record const& record : index.OfItem(proto->ItemId))
    {
        // WI21b: a group long buff (the raid drums) joins the slots' items and coatings
        bool const slotted = ItemUse::IsBuffSlot(record.exclude) || record.exclude == ItemUse::Exclude::Coating;
        if (!slotted && !ItemUse::PartyArea(record))
            continue;

        auto const same = std::find_if(held.list.begin(), held.list.end(), [&](ItemUse::UsableEntry const& entry)
                                       { return entry.record == index.IdOf(record); });
        if (same != held.list.end())
        {
            same->count += item->GetCount();
            continue;
        }

        ItemUse::Classified const classified = ItemUse::Classify(record);
        if (!slotted && classified.kind != ItemUse::Kind::LongBuff)
            continue;
        ItemUse::UsableEntry entry;
        entry.record = index.IdOf(record);
        entry.item = ItemUse::ItemRef{proto->ItemId, item->GetGUID().GetRawValue(), ItemUse::SLOT_BAGS};
        entry.kind = classified.kind;
        entry.sub = classified.sub;
        entry.rank = classified.rank;
        entry.count = item->GetCount();
        entry.consumed = record.consumed;
        entry.replaceCopper = record.replaceCopper;
        entry.ready = !bot->GetSpellHistory()->HasCooldown(record.spellId, proto->ItemId);
        entry.shape = record.shape;
        if (!slotted)
        {
            entry.partyArea = true;
            entry.raidArea = ItemUse::RaidArea(record);
            entry.coverAuras = ItemUse::GroupItemAuraOf(record.spellId).covers;
            entry.radiusYards = record.radiusYards;
        }
        held.list.push_back(entry);
        held.records.push_back(record);
    }
}

void ReadBags(Player* bot, Holdings& held)
{
    ItemUseIndex const& index = ItemUseIndex::Get();
    ReadQuestUnits(bot, held);
    for (std::uint8_t slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        AddItem(bot, bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot), index, held);
    for (std::uint8_t bag = INVENTORY_SLOT_BAG_START; bag < INVENTORY_SLOT_BAG_END; ++bag)
        if (Bag* pack = bot->GetBagByPos(bag))
            for (std::uint32_t slot = 0; slot < pack->GetBagSize(); ++slot)
                AddItem(bot, pack->GetItemByPos(static_cast<std::uint8_t>(slot)), index, held);
    // a scroll's or a gem's piece may change without the bags (a new piece worn, an enchant or a gem put on): the
    // read sees it
    if (!held.scrolls.empty() || !held.gems.empty())
        for (UpkeepGear::Body const gear : UpkeepGear::BodiesOf(bot))
            for (std::uint8_t slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
                if (Item* piece = UpkeepGear::PieceAt(bot, gear, slot))
                {
                    held.worn.push_back(piece->GetEntry());
                    held.worn.push_back(piece->GetEnchantmentId(PERM_ENCHANTMENT_SLOT));
                    if (!held.gems.empty())
                        for (std::uint32_t enchantSlot = SOCK_ENCHANTMENT_SLOT;
                             enchantSlot <= PRISMATIC_ENCHANTMENT_SLOT; ++enchantSlot)
                            held.worn.push_back(piece->GetEnchantmentId(EnchantmentSlot(enchantSlot)));
                }
}

// The spell's groups, with their parents: the store expands groups of groups
SpellSpellGroupMapBounds GroupsOf(SpellInfo const* info)
{
    SpellInfo const* first = info->GetFirstRankSpell();
    return sSpellMgr->GetSpellSpellGroupMapBounds(first ? first->Id : info->Id);
}

// The groups of each positive aura on the bot that lasts longer than BUFF_RENEW_MS or has no end, with the largest
// amount of its effects
void ReadAuras(Player* bot, Holdings& held)
{
    for (auto const& [spellId, application] : bot->GetAppliedAuras())
    {
        Aura const* aura = application ? application->GetBase() : nullptr;
        if (!aura || aura->IsPassive() || !application->IsPositive())
            continue;
        std::int32_t const left = aura->GetDuration();
        if (left >= 0 && left <= static_cast<std::int32_t>(ItemUse::BUFF_RENEW_MS))
            continue;

        std::int32_t amount = 0;
        for (std::uint8_t i = 0; i < MAX_SPELL_EFFECTS; ++i)
            if (AuraEffect const* effect = aura->GetEffect(i))
                amount = std::max(amount, std::abs(effect->GetAmount()));
        SpellSpellGroupMapBounds const bounds = GroupsOf(aura->GetSpellInfo());
        for (auto group = bounds.first; group != bounds.second; ++group)
        {
            held.auraGroups.push_back(static_cast<std::uint32_t>(group->second));
            held.auraAmounts.push_back(amount);
        }
    }
}

// EF4: the groups of the auras that took a buff of the bot and whose casters are in its group
void ReadCompanions(Player* bot, ItemUse::BuffEnds& ends, Holdings& held)
{
    Group const* group = bot->GetGroup();
    auto const inGroup = [group](std::uint64_t owner) { return group && group->IsMember(ObjectGuid(owner)); };
    for (std::uint32_t const spellId : ends.CompanionSpells(inGroup))
        if (SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId))
        {
            SpellSpellGroupMapBounds const bounds = GroupsOf(info);
            for (auto of = bounds.first; of != bounds.second; ++of)
                held.companionGroups.push_back(static_cast<std::uint32_t>(of->second));
        }
}

// WI21b: each held group buff's reach now (GroupGain over the members within its radius); nothing without one
void ReadReach(Player* bot, Holdings& held)
{
    for (std::size_t i = 0; i < held.list.size(); ++i)
    {
        if (!ItemUse::GroupBuff(held.list[i], held.records[i]))
            continue;
        held.reach.resize(held.list.size());
        ItemUse::GroupReach const reach = ItemUse::GroupReachNow(bot, held.list[i]);
        held.reach[i] = {reach.inReach, reach.members,
                         static_cast<std::uint8_t>(std::min(reach.members + (reach.user ? 1 : 0), 255))};
    }
}

void ReadCoats(Player* bot, Holdings& held)
{
    for (std::size_t i = 0; i < COAT_SLOTS.size(); ++i)
    {
        Item* weapon = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, COAT_SLOTS[i]);
        held.coat[i] = weapon ? weapon->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT) : 0;
    }
}

std::uint64_t SignatureOf(Holdings const& held)
{
    std::uint64_t hash = FNV_OFFSET;
    Mix(hash, held.coat[0]);
    Mix(hash, held.coat[1]);
    for (ItemUse::UsableEntry const& entry : held.list)
    {
        Mix(hash, entry.record);
        Mix(hash, entry.count);
        Mix(hash, entry.ready);
    }
    for (std::size_t i = 0; i < held.auraGroups.size(); ++i)
    {
        Mix(hash, held.auraGroups[i]);
        Mix(hash, static_cast<std::uint32_t>(held.auraAmounts[i]));
    }
    for (std::uint32_t const group : held.companionGroups)
        Mix(hash, group);
    for (Item const* scroll : held.scrolls)
    {
        Mix(hash, scroll->GetEntry());
        Mix(hash, scroll->GetCount());
    }
    for (Item const* gem : held.gems)
    {
        Mix(hash, gem->GetEntry());
        Mix(hash, gem->GetCount());
    }
    for (std::size_t i = 0; i < held.glyphs.size(); ++i)
    {
        Mix(hash, held.glyphs[i]->GetEntry());
        Mix(hash, static_cast<std::uint32_t>(held.glyphFor[i].use) << 8 | held.glyphFor[i].slot);
    }
    for (std::uint32_t const value : held.worn)
        Mix(hash, value);
    for (ItemUse::BuffReach const& reach : held.reach)
        Mix(hash, static_cast<std::uint32_t>(reach.inReach) << 8 | reach.members);
    return hash;
}

// Economy 3 EF4: what the bot's last buff of the item ended by (the aura that took its place), how long after its use
// and how long ago. Nothing at the first use of the item since the login
WorldLogFormat::Alternatives LastEnd(ItemUse::BuffEnds const& ends, std::uint32_t entry, std::uint32_t nowMs)
{
    ItemUse::LastBuff const* last = ends.Find(entry);
    if (!last)
        return {};
    bool const on = last->end == ItemUse::BuffEnd::On;
    std::uint32_t const endMs = on ? nowMs : last->endMs;
    return {{ItemUse::BuffEndWord(last->end), static_cast<float>(last->bySpell)},
            {"by_other", last->byOther ? 1.0f : 0.0f},
            {"lasted_s", static_cast<float>(getMSTimeDiff(last->usedMs, endMs)) / 1000.0f},
            {"gone_s", static_cast<float>(getMSTimeDiff(endMs, nowMs)) / 1000.0f}};
}

// WI22d: the held gems' one socket request (the worn piece they gain most on, GemRules.h; with none, the piece of the
// stored PvP set, VL22) and a reason for each
// held gem it leaves in the bags: keep (it fits a socket, nothing gains by it) or no_socket
struct GemPick
{
    GemReader::Socketing socketing;
    bool stored{false};
    std::vector<std::pair<std::uint32_t, std::string_view>> skips;
};

GemPick PickGems(Player* bot, std::vector<Item*> const& gems)
{
    GemPick pick;
    if (gems.empty())
        return pick;
    GemReader::Held held;
    for (UpkeepGear::Body const gear : UpkeepGear::BodiesOf(bot))
    {
        StatsWeightCalculator calculator(bot);
        UpkeepGear::SetUp(calculator, bot, gear);
        held = GemReader::HeldOf(bot, gems, calculator);
        pick.socketing = GemReader::Best(bot, held, calculator, gear);
        pick.stored = gear == UpkeepGear::Body::PvpSet;
        if (pick.socketing.piece)
            break;
    }
    for (GemRules::Gem const& gem : held.candidates)
    {
        bool const used = std::any_of(pick.socketing.gems.begin(), pick.socketing.gems.end(),
                                      [&gem](Item const* item) { return item && item->GetEntry() == gem.entry; });
        if (!used)
            pick.skips.emplace_back(gem.entry, GemReader::FitsWorn(bot, gem) ? "keep" : "no_socket");
    }
    return pick;
}

// Economy EC62b: a row for each held glyph that stays in the bags, when its reason is new: a scribe's stock of glyphs
// writes none again
void WriteGlyphSkips(Player* bot, Holdings const& held, ItemUse::BuffState& state)
{
    std::vector<std::pair<std::uint32_t, GlyphRules::HeldFor>> skips;
    for (std::size_t i = 0; i < held.glyphs.size(); ++i)
    {
        GlyphRules::HeldFor const use = held.glyphFor[i].use;
        if (use == GlyphRules::HeldFor::Slot)
            continue;
        skips.emplace_back(held.glyphs[i]->GetEntry(), use);
        if (std::find(state.glyphSkips.begin(), state.glyphSkips.end(), skips.back()) == state.glyphSkips.end())
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::ItemBuff, "skip:glyph",
                               use == GlyphRules::HeldFor::OtherGroup ? "other_group" : "stock", 0.0f, {},
                               skips.back().first);
    }
    state.glyphSkips = std::move(skips);
}

// The bot the picker reads: its role and stat weights, level, what is ahead, its long auras, its spending traits.
// BuffBot holds spans: its stat weights are read from the caller's weights, its auras from held; both outlive it
ItemUse::BuffBot BuffBotOf(PlayerbotAI* botAI, Player* bot, Holdings const& held, ItemUse::Ahead ahead,
                           ItemUse::BuffWeights& weights)
{
    ItemUse::Role const role = RoleOf(bot);
    weights = WeightsOf(bot, role, held.list.front().item.entry);
    std::optional<TraitRules::BotTraits> const traits = BotTraitMgr::instance().Find(bot->GetGUID().GetCounter());
    WorldTravel::SlotMeasure const& measure =
        botAI->GetAiObjectContext()->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet();
    WorldTravel::SlotRates const rates = WorldTravel::CurrentRates(
        measure, sPlayerbotAIConfig.WorldTravel.SlotBands[WorldTravel::LevelBand(bot->GetLevel())]);
    float const earn = std::clamp(rates.EarnCopperPerMinute, 0.0f, 4294967295.0f);

    ItemUse::BuffBot buffBot;
    buffBot.role = role;
    buffBot.level = static_cast<std::uint8_t>(std::min<std::uint32_t>(bot->GetLevel(), 255));
    buffBot.ahead = ahead;
    buffBot.auraGroups = held.auraGroups;
    buffBot.auraAmounts = held.auraAmounts;
    buffBot.companionGroups = held.companionGroups;
    buffBot.statWeights = weights;
    buffBot.thrift = traits ? ItemUse::SpendThrift(*traits) : 0.0f;
    buffBot.daring = traits ? ItemUse::SpendDaring(*traits) : 0.0f;
    buffBot.earnCopperPerMinute = static_cast<std::uint32_t>(earn);
    buffBot.deathCopper = ItemUse::DeathCopper(buffBot.earnCopperPerMinute, 0);
    buffBot.control = InControl(botAI, bot);
    buffBot.classMask = 1u << (bot->getClass() - 1);
    buffBot.reach = held.reach;
    constexpr uint32 SPELL_MUTILATE_RANK_1 = 1329;
    // class matchups VM10: in a battleground or an arena, or by the console's word; not while only queued, when the bot
    // still fights creatures
    buffBot.slows = ahead == ItemUse::Ahead::Battleground && (InMatch(bot) || !bot->InBattlegroundQueue());
    buffBot.stacks = bot->HasSpell(SPELL_MUTILATE_RANK_1);  // the Assassination talent: Envenom spends the stacks
    return buffBot;
}

// WI8b: a coating for each worn melee weapon (the hunter and the shaman have none: the hunter's weights carry no
// weapon damage, the shaman's imbues are spells). A use takes one from the stack, so the second hand reads the rest
struct HandPick
{
    ItemUse::CoatPick pick;
    std::uint8_t slot{0};
};

std::vector<HandPick> PickCoats(Player* bot, ItemUse::BuffBot const& buffBot, Holdings const& held)
{
    std::vector<HandPick> coats;
    if (ItemUse::CoatsWeapons(static_cast<std::uint8_t>(bot->getClass())) &&
        std::any_of(held.records.begin(), held.records.end(),
                    [](ItemUse::Record const& record) { return record.exclude == ItemUse::Exclude::Coating; }))
    {
        std::vector<ItemUse::UsableEntry> coatList = held.list;
        std::vector<ItemUse::BuffWeights> coatStats;
        std::vector<ItemUse::PoisonKind> coatKinds;
        coatStats.reserve(held.records.size());
        coatKinds.reserve(held.records.size());
        for (ItemUse::Record const& record : held.records)
        {
            bool const coating = record.exclude == ItemUse::Exclude::Coating;
            coatStats.push_back(coating ? CoatingStats(record) : ItemUse::BuffWeights{});
            coatKinds.push_back(coating && record.needs.classMask ? PoisonKindOf(record) : ItemUse::PoisonKind::None);
        }
        for (std::size_t hand = 0; hand < COAT_SLOTS.size(); ++hand)
        {
            Item* weapon = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, COAT_SLOTS[hand]);
            if (!weapon)
                continue;
            ItemUse::CoatPick const pick =
                ItemUse::PickCoating(buffBot, coatList, held.records, coatStats, ViewOfWeapon(weapon), hand == 1,
                                     coatKinds, PoisonKindOfEnchant(held.coat[hand]));
            if (pick.index < 0)
                continue;
            coats.push_back({pick, COAT_SLOTS[hand]});
            if (pick.use)
                --coatList[static_cast<std::size_t>(pick.index)].count;
        }
    }
    return coats;
}

// The causes that may pass a moment later (a cooldown, a cast, a fight, the engine's own wait): asked again
bool Retries(ItemUse::Cause cause)
{
    return cause == ItemUse::Cause::NotReady || cause == ItemUse::Cause::Busy || cause == ItemUse::Cause::InFight ||
           cause == ItemUse::Cause::Flight || cause == ItemUse::Cause::Seated || cause == ItemUse::Cause::Engine;
}

// A weapon's temporary enchantment, taken off for another
struct WipedCoat
{
    std::uint32_t id;
    std::uint32_t leftMs;
    std::uint32_t charges;
};

WipedCoat WipeCoat(Player* bot, Item* weapon)
{
    // Taking the effect off writes the time left to the item
    bot->ApplyEnchantment(weapon, TEMP_ENCHANTMENT_SLOT, false);
    WipedCoat const coat{weapon->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT),
                         weapon->GetEnchantmentDuration(TEMP_ENCHANTMENT_SLOT),
                         weapon->GetEnchantmentCharges(TEMP_ENCHANTMENT_SLOT)};
    weapon->ClearEnchantment(TEMP_ENCHANTMENT_SLOT);
    return coat;
}

void GiveCoatBack(Player* bot, Item* weapon, WipedCoat const& coat)
{
    weapon->SetEnchantment(TEMP_ENCHANTMENT_SLOT, coat.id, coat.leftMs, coat.charges);
    bot->ApplyEnchantment(weapon, TEMP_ENCHANTMENT_SLOT, true);
}

// The queue's next pick: Check first (a refusal at Check writes no row), then Use (its one row)
bool UseNext(Player* bot, ItemUse::BuffState& state, std::uint32_t nowMs)
{
    if (ItemUse::Pending(bot))
        return false;

    while (!state.queue.empty())
    {
        ItemUse::BuffUse const next = state.queue.front();
        // VL22: a piece of the stored PvP set; the world thread does it and writes the row
        if (next.storedPiece)
        {
            state.queue.erase(state.queue.begin());
            if (getMSTimeDiff(state.queuedMs, nowMs) > ItemUse::BUFF_QUEUE_MS)
                continue;
            Loadout::SetUpgrade upgrade;
            upgrade.key = next.slot;
            upgrade.pieceGuid = next.storedPiece;
            if (!next.Socket())
                upgrade.scroll = ObjectGuid(next.itemGuid);
            for (std::size_t i = 0; i < next.gems.size(); ++i)
                upgrade.gems[i] = ObjectGuid(next.gems[i]);
            Loadout::QueueSetUpgrade(bot, upgrade);
            state.triedMs = nowMs;
            return true;
        }
        // WI22d: a socket request, CheckSocket then Socket (its one row)
        if (next.Socket())
        {
            ItemUse::SocketRequest const request{next.itemGuid, next.gems, ItemUse::Caller::Buff};
            ItemUse::Cause const cause = getMSTimeDiff(state.queuedMs, nowMs) > ItemUse::BUFF_QUEUE_MS
                                             ? ItemUse::Cause::NotReady
                                             : ItemUse::CheckSocket(bot, request);
            state.triedMs = nowMs;
            if (cause == ItemUse::Cause::None)
            {
                state.queue.erase(state.queue.begin());
                ItemUse::Socket(bot, request);
                return true;
            }
            if (Retries(cause) && getMSTimeDiff(state.queuedMs, nowMs) <= ItemUse::BUFF_QUEUE_MS)
                return false;
            LOG_DEBUG("playerbots", "[ItemBuff] {} queued socket request of gem {} dropped at check: {}",
                      bot->GetName(), next.entry, ItemUse::CauseWord(cause));
            state.queue.erase(state.queue.begin());
            continue;
        }
        Item* item = bot->GetItemByGuid(ObjectGuid(next.itemGuid));
        if (!item)
            item = bot->GetItemByEntry(next.entry);
        bool const onPiece = next.slot != ItemUse::BUFF_SELF;
        Item* weapon = onPiece ? bot->GetItemByPos(INVENTORY_SLOT_BAG_0, next.slot) : nullptr;
        bool const late = getMSTimeDiff(state.queuedMs, nowMs) > ItemUse::BUFF_QUEUE_MS;
        if (!item || (onPiece && !weapon) || late)
        {
            // a glyph whose time ran out (a fight, a cast) is picked again at the next read
            if (late && next.glyphSlot != ItemUse::NO_GLYPH)
                state.signature = 0;
            state.queue.erase(state.queue.begin());
            continue;
        }

        // a poison in another's place: the old one is wiped off when the bot can put the new one on, as a player
        // cancels it; the engine's check asks a bare weapon, so a refusal gives it back below
        std::optional<WipedCoat> wiped;
        if (weapon && next.coat && weapon->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT))
        {
            if (bot->IsInCombat() || bot->isMoving() || bot->IsNonMeleeSpellCast(false))
            {
                state.triedMs = nowMs;
                return false;
            }
            wiped = WipeCoat(bot, weapon);
        }

        ItemUse::Request request = weapon ? ItemUse::OnItem(item, weapon, ItemUse::Caller::Buff)
                                          : ItemUse::OnSelf(item, ItemUse::Caller::Buff);
        if (next.glyphSlot != ItemUse::NO_GLYPH)
            request.glyphSlot = next.glyphSlot;
        std::uint32_t engine = 0;
        ItemUse::Cause cause = ItemUse::Check(bot, request, &engine);
        // WPC36b: the core casts no item mounted; a player's client leaves a ground mount for the use (the hearth's
        // rule, UseHearthStone), in the air that would be a fall. Asked again at once, before a trip mounts again
        bool gotOff = false;
        if (cause == ItemUse::Cause::Engine && engine == SPELL_FAILED_NOT_MOUNTED && !bot->IsFlying() &&
            !bot->IsInFlight())
        {
            CheckMountStateAction::Dismount(bot, MountRules::How::Item);
            gotOff = true;
            engine = 0;
            cause = ItemUse::Check(bot, request, &engine);
        }
        state.triedMs = nowMs;
        if (wiped && cause != ItemUse::Cause::None)
            GiveCoatBack(bot, weapon, *wiped);
        if (cause == ItemUse::Cause::None)
        {
            state.queue.erase(state.queue.begin());
            ItemUse::UseResult const used = ItemUse::Use(bot, request);
            // still walking: nothing was sent, the entry stays for when the bot stands
            if (used.cause == ItemUse::Cause::Moving)
            {
                if (wiped)
                    GiveCoatBack(bot, weapon, *wiped);
                state.queue.insert(state.queue.begin(), next);
                return false;
            }
            // a food that is eaten sitting: standing up would end it before its buff
            SpellInfo const* info = sSpellMgr->GetSpellInfo(used.spellId);
            if (used.outcome == ItemUse::Outcome::Used && info &&
                (info->AuraInterruptFlags & AURA_INTERRUPT_FLAG_NOT_SEATED))
                state.mealMs = nowMs;
            return true;
        }
        if (ItemUse::StaysQueued(Retries(cause), gotOff))
            return false;
        // a refusal at Check writes no row: the debug log names the dropped use and the engine's result
        LOG_DEBUG("playerbots", "[ItemBuff] {} queued use of item {} dropped at check: {} (engine {}, got off {})",
                  bot->GetName(), next.entry, ItemUse::CauseWord(cause), engine, gotOff);
        // the item stays in the bags: a changed signature has the next read pick it again
        if (gotOff)
            state.signature = 0;
        state.queue.erase(state.queue.begin());
    }
    return false;
}
}  // namespace

void UseBuffsStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    Strategy::InitTriggers(triggers);
    triggers.push_back(new TriggerNode("buff ahead", {NextAction("use buff items", ACTION_NORMAL + 2.0f)}));
}

BuffAheadTrigger::BuffAheadTrigger(PlayerbotAI* botAI)
    : Trigger(botAI, "buff ahead", static_cast<int32_t>(ItemUse::BUFF_TRIGGER_MS))
{
}

bool BuffAheadTrigger::IsActive()
{
    if (!bot->IsAlive() || bot->IsInCombat() || bot->IsInFlight() ||
        !TestConstraints::UsesItemsOnItsOwn(botAI->testConstraints))
        return false;

    ItemUse::BotItems const* items = botAI->botItems.get();
    if (!items || !items->buffs.started)
        return true;

    ItemUse::BuffState const& state = items->buffs;
    if (static_cast<std::uint8_t>(AheadOf(botAI, bot)) != state.seenAhead || InMatch(bot) != state.seenMatch ||
        items->aheadSerial != state.seenSerial)
        return true;

    std::uint32_t const now = getMSTime();
    if (!state.queue.empty())
        return !items->active && getMSTimeDiff(state.triedMs, now) >= ItemUse::BUFF_RETRY_MS;
    return getMSTimeDiff(state.checkedMs, now) >= ItemUse::BUFF_CHECK_MS;
}

bool UseBuffItemsAction::Execute(Event /*event*/)
{
    ItemUse::BotItems& items = ItemsOf(botAI);
    ItemUse::BuffState& state = items.buffs;
    std::uint32_t const now = getMSTime();
    ItemUse::Ahead const ahead = AheadOf(botAI, bot);
    bool const match = InMatch(bot);
    bool const changed = !state.started || static_cast<std::uint8_t>(ahead) != state.seenAhead ||
                         match != state.seenMatch || items.aheadSerial != state.seenSerial;
    state.started = true;
    state.seenAhead = static_cast<std::uint8_t>(ahead);
    state.seenMatch = match;
    state.seenSerial = items.aheadSerial;
    // the next queued use; a buff meal holds the bot until its buff is there, a fight ends the wait
    auto const useNext = [&]
    {
        bool const used = UseNext(bot, state, now);
        if (used && state.mealMs == now)
            SetDuration(ItemUse::BUFF_MEAL_MS);
        return used;
    };
    if (!changed && !state.queue.empty())
        return useNext();

    state.checkedMs = now;
    Holdings held;
    ReadBags(bot, held);
    ReadCoats(bot, held);
    if (!held.list.empty())
    {
        ReadAuras(bot, held);
        ReadCompanions(bot, items.buffEnds, held);
        ReadReach(bot, held);
    }
    std::uint64_t const signature = SignatureOf(held);
    bool const same = signature == state.signature;
    state.signature = signature;
    if (!changed && same)
        return false;

    state.queue.clear();
    // WPC36b: a held enchant scroll goes on the worn piece it is worth most on, one at a time
    std::vector<EnchantPieces::ScrollUse> const scrolls = EnchantPieces::ScrollUsesOf(botAI, held.scrolls);
    // WI22d: the held gems go into the one worn piece they gain most on, one socket request a read
    GemPick const gems = PickGems(bot, held.gems);
    WriteGlyphSkips(bot, held, state);
    bool const glyphs = std::any_of(held.glyphFor.begin(), held.glyphFor.end(), [](GlyphRules::HeldAnswer const& answer)
                                    { return answer.use == GlyphRules::HeldFor::Slot; });
    if (held.list.empty() && scrolls.empty() && held.gems.empty() && !glyphs)
        return false;

    ItemUse::BuffWeights weights{};
    std::vector<ItemUse::BuffPick> picks;
    std::vector<HandPick> coats;
    if (!held.list.empty())
    {
        ItemUse::BuffBot const buffBot = BuffBotOf(botAI, bot, held, ahead, weights);
        picks = ItemUse::PickBuffs(buffBot, held.list, held.records);
        coats = PickCoats(bot, buffBot, held);
    }

    // A read that found the bags or auras changed (the bot's own uses among them) writes its rows only when it uses
    // something; a change of what is ahead (or the console's order) writes them always
    if (!changed && std::none_of(picks.begin(), picks.end(), [](ItemUse::BuffPick const& pick) { return pick.use; }) &&
        std::none_of(coats.begin(), coats.end(), [](HandPick const& hand) { return hand.pick.use; }) &&
        std::none_of(scrolls.begin(), scrolls.end(), [](EnchantPieces::ScrollUse const& use)
                     { return use.verdict == EnchantPieces::ScrollVerdict::Use; }) &&
        !gems.socketing.piece && !glyphs)
        return false;

    ItemUse::BuffUse food;
    for (ItemUse::BuffPick const& pick : picks)
    {
        ItemUse::UsableEntry const& entry = held.list[pick.usable];
        std::string const choice = ItemUse::BuffChoice(pick);
        WorldLogFormat::Alternatives last;
        if (pick.use)
            last = LastEnd(items.buffEnds, entry.item.entry, now);
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::ItemBuff, choice, ItemUse::BuffReasonWord(pick.reason),
                           pick.score, last, entry.item.entry);
        if (!pick.use)
            continue;
        // a buff food is eaten sitting: any later use would stand the bot up, so it comes last
        ItemUse::BuffUse const use{entry.item.guid, entry.item.entry, ItemUse::BUFF_SELF};
        if (pick.slot == ItemUse::Exclude::WellFed)
            food = use;
        else
            state.queue.push_back(use);
    }
    for (HandPick const& hand : coats)
    {
        ItemUse::UsableEntry const& entry = held.list[static_cast<std::size_t>(hand.pick.index)];
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::ItemBuff, ItemUse::CoatChoice(hand.pick),
                           ItemUse::BuffReasonWord(hand.pick.reason), hand.pick.score, {}, entry.item.entry);
        if (!hand.pick.use)
            continue;
        ItemUse::BuffUse use{entry.item.guid, entry.item.entry, hand.slot};
        use.coat = true;
        state.queue.push_back(use);
    }
    for (EnchantPieces::ScrollUse const& use : scrolls)
    {
        if (use.verdict == EnchantPieces::ScrollVerdict::Later)
            continue;
        bool const put = use.verdict == EnchantPieces::ScrollVerdict::Use;
        std::string_view const reason = put                                                  ? "enchant"
                                        : use.verdict == EnchantPieces::ScrollVerdict::Stock ? "stock"
                                                                                             : "no_piece";
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::ItemBuff, put ? "use:scroll" : "skip:scroll", reason,
                           static_cast<float>(use.worth),
                           {{"slot", static_cast<float>(use.slot)}, {"set", use.storedPiece ? 1.0f : 0.0f}},
                           use.scroll->GetEntry());
        if (put)
        {
            ItemUse::BuffUse scroll{use.scroll->GetGUID().GetRawValue(), use.scroll->GetEntry(), use.slot};
            scroll.storedPiece = use.storedPiece;
            state.queue.push_back(scroll);
        }
    }
    // after the scrolls, before the buff food (eaten sitting)
    if (GemReader::Socketing const& socketing = gems.socketing; socketing.piece)
    {
        ItemUse::BuffUse use{socketing.piece->GetGUID().GetRawValue(), 0, socketing.slot};
        use.storedPiece = gems.stored ? socketing.piece->GetGUID().GetCounter() : 0;
        for (std::size_t i = 0; i < use.gems.size(); ++i)
            if (Item const* gem = socketing.gems[i])
            {
                use.gems[i] = gem->GetGUID().GetRawValue();
                use.entry = use.entry ? use.entry : gem->GetEntry();
            }
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::ItemBuff, "use:gem", "socket", socketing.gain,
                           {{"slot", static_cast<float>(socketing.slot)}, {"set", gems.stored ? 1.0f : 0.0f}},
                           use.entry);
        if (use.Socket())
            state.queue.push_back(use);
    }
    for (auto const& [entry, reason] : gems.skips)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::ItemBuff, "skip:gem", reason, 0.0f, {}, entry);
    // economy EC62b: the glyphs the active group lacks, each into its slot (over: the glyph it replaces, 0 none)
    for (std::size_t i = 0; i < held.glyphs.size(); ++i)
    {
        GlyphRules::HeldAnswer const& answer = held.glyphFor[i];
        if (answer.use != GlyphRules::HeldFor::Slot)
            continue;
        ItemUse::BuffUse use{held.glyphs[i]->GetGUID().GetRawValue(), held.glyphs[i]->GetEntry(), ItemUse::BUFF_SELF};
        use.glyphSlot = answer.slot;
        std::uint32_t const over = bot->GetGlyph(answer.slot);
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::ItemBuff, "use:glyph", over ? "replaces" : "empty_slot",
                           0.0f, {{"slot", static_cast<float>(answer.slot)}, {"over", static_cast<float>(over)}},
                           use.entry);
        state.queue.push_back(use);
    }
    if (food.entry)
        state.queue.push_back(food);
    state.queuedMs = now;
    return useNext();
}

namespace ItemUse
{
std::array<std::uint32_t, 2> CoatingPicksOf(PlayerbotAI* botAI)
{
    std::array<std::uint32_t, 2> entries{};
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot)
        return entries;

    Holdings held;
    ReadBags(bot, held);
    if (held.list.empty())
        return entries;
    ReadCoats(bot, held);
    ReadAuras(bot, held);
    ItemUse::BuffWeights weights{};
    ItemUse::BuffBot const buffBot = BuffBotOf(botAI, bot, held, AheadOf(botAI, bot), weights);
    for (HandPick const& hand : PickCoats(bot, buffBot, held))
        entries[hand.slot == EQUIPMENT_SLOT_MAINHAND ? 0 : 1] =
            held.list[static_cast<std::size_t>(hand.pick.index)].item.entry;
    return entries;
}
}  // namespace ItemUse
