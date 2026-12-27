/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "WarlockActions.h"

#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "EnemyPicture.h"
#include "Event.h"
#include "Item.h"
#include "Map.h"
#include "ObjectGuid.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "ServerFacade.h"
#include "SoulstoneRules.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "Unit.h"
#include "Upkeep.h"
#include "WarlockShards.h"
#include "WarlockTap.h"
#include "WarlockTriggers.h"

// Affliction drains as its execute while under 26 shards. The other specs drain only for a shard (upkeep WU7b): a
// warlock not granted the handed-out shard gets its shards from Drain Soul alone, up to a few for its pet, stones
// and Shadowburn or Soul Fire; a granted one keeps today's rotation
bool CastDrainSoulAction::isUseful()
{
    return WarlockShards::DrainSoulAllows(botAI->HasStrategy("affli", BOT_STATE_COMBAT),
                                          AI_VALUE2(uint32, "item count", "soul shard"),
                                          Upkeep::Granted(bot, UpkeepKind::Reagent));
}

// Soul Fire leaves the pet's shard, except under Decimation, where the cast takes none (KC.35, KC.40)
bool CastSoulFireAction::isUseful()
{
    return WarlockShards::SoulFireAllows(AI_VALUE2(uint32, "item count", "soul shard"),
                                         botAI->HasAura("decimation", bot));
}

// Life Tap costs health: allowed while health stands above the medium line (KC.33), and with enemy players about only
// once the mana runs out
bool CastLifeTapAction::isUseful()
{
    if (EnemyPicture::Around(botAI).may && !WarlockTap::ManaAsksAmongPlayers(AI_VALUE2(uint8, "mana", "self target")))
        return false;
    return WarlockTap::HealthAllows(AI_VALUE2(uint8, "health", "self target"), sPlayerbotAIConfig.MediumHealth);
}

// Dark Pact: the pet's mana for the bot's, when the tap may not (KC.33)
bool CastDarkPactAction::isUseful()
{
    Pet* pet = bot->GetPet();
    return WarlockTap::DarkPactAllows(pet && pet->IsAlive(), pet ? pet->GetPower(POWER_MANA) : 0,
                                      AI_VALUE2(uint8, "health", "self target"), sPlayerbotAIConfig.MediumHealth);
}

// Health Funnel costs the bot's health: allowed while health stands above the medium line, as the tap (KC.41)
bool CastHealthFunnelAction::isUseful()
{
    Pet* pet = bot->GetPet();
    return pet && pet->IsAlive() &&
           WarlockTap::HealthAllows(AI_VALUE2(uint8, "health", "self target"), sPlayerbotAIConfig.MediumHealth);
}

// Banish holds only an elemental or a demon
bool CastBanishOnCcAction::isPossible()
{
    Unit* target = GetTarget();
    if (!target)
        return false;

    // Only possible on elementals or demons
    uint32 creatureType = target->GetCreatureType();
    if (creatureType != CREATURE_TYPE_DEMON && creatureType != CREATURE_TYPE_ELEMENTAL)
        return false;

    // Use base class to check spell available, range, etc
    return CastCrowdControlSpellAction::isPossible();
}

// Fear holds no mechanical or undead creature
bool CastFearOnCcAction::isPossible()
{
    Unit* target = GetTarget();
    if (!target)
        return false;

    // Fear cannot be cast on mechanical or undead creatures
    uint32 creatureType = target->GetCreatureType();
    if (creatureType == CREATURE_TYPE_MECHANICAL || creatureType == CREATURE_TYPE_UNDEAD)
        return false;

    // Use base class to check spell available, range, etc
    return CastCrowdControlSpellAction::isPossible();
}

// Checks if the enemies are close enough to use Shadowflame
bool CastShadowflameAction::isUseful()
{
    Unit* target = AI_VALUE(Unit*, "current target");
    if (!target)
        return false;
    bool facingTarget = AI_VALUE2(bool, "facing", "current target");
    bool targetClose = bot->IsWithinCombatRange(target, 7.0f);  // 7 yard cone
    return facingTarget && targetClose;
}

// KC.32: the radius is the first effect's, read from the spell the bot knows, so a rank's own radius holds
bool CastHowlOfTerrorAction::isUseful()
{
    if (!CastSpellAction::isUseful())
        return false;

    uint32 const spellId = AI_VALUE2(uint32, "spell id", getSpell());
    if (botAI->GetTacticContext() != TacticContext::Pve)
        return EnemyPicture::FearReaches(botAI, spellId);

    SpellInfo const* info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
    if (!info || !info->Effects[EFFECT_0].HasRadius())
        return false;

    // The fear is round the bot: some enemy on it stands inside, wherever the present target is (class combat KE3c)
    float const yards = info->Effects[EFFECT_0].CalcRadius(bot);
    Unit::AttackerSet const& attackers = bot->getAttackers();
    return std::any_of(attackers.begin(), attackers.end(),
                       [this, yards](Unit const* attacker) { return bot->IsWithinDistInMap(attacker, yards); });
}

// Checks if the enemies are close enough to use Hellfire
bool CastHellfireAction::isUseful()
{
    Unit* target = AI_VALUE(Unit*, "current target");
    if (!target)
        return false;

    return bot->IsWithinCombatRange(target, 5.0f);  // 5 yard AoE radius
}

// Checks if the "warlock tank" strategy is active, and if so, prevents the use of Soulshatter
bool CastSoulshatterAction::isUseful()
{
    if (botAI->HasStrategy("tank", BOT_STATE_COMBAT))
        return false;
    Unit* target = AI_VALUE(Unit*, "current target");
    return !(target && target->IsPlayer());  // players have no threat
}

// Checks if the bot has enough bag space to create a soul shard, then does so
bool CreateSoulShardAction::Execute(Event /*event*/)
{
    Player* bot = botAI->GetBot();
    if (!bot)
        return false;

    ItemPosCountVec dest;
    uint32 count = 1;
    if (bot->CanStoreNewItem(NULL_BAG, NULL_SLOT, dest, WarlockShards::ITEM, count) == EQUIP_ERR_OK)
    {
        bot->StoreNewItem(dest, WarlockShards::ITEM, true, Item::GenerateItemRandomPropertyId(WarlockShards::ITEM));
        SQLTransaction<CharacterDatabaseConnection> trans = CharacterDatabase.BeginTransaction();
        bot->SaveInventoryAndGoldToDB(trans);
        CharacterDatabase.CommitTransaction(trans);
        Upkeep::Note(bot, UpkeepKind::Reagent, "soul_shard", WarlockShards::ITEM, 1);
        return true;
    }
    return false;
}

// Checks if the bot has fewer soul shards than the keep line, allowing a new one. A shard from nothing is a
// handout: a warlock not granted Reagent (a persistent bot) drains its shards instead
bool CreateSoulShardAction::isUseful()
{
    Player* bot = botAI->GetBot();
    if (!bot || !Upkeep::Granted(bot, UpkeepKind::Reagent))
        return false;

    uint32 currentShards = bot->GetItemCount(WarlockShards::ITEM, false);  // false = only bags

    // Only allow if under the keep line AND there is space for a new shard
    ItemPosCountVec dest;
    uint32 count = 1;
    bool hasSpace = (bot->CanStoreNewItem(NULL_BAG, NULL_SLOT, dest, WarlockShards::ITEM, count) == EQUIP_ERR_OK);

    return WarlockShards::HandoutAllows(true, currentShards, hasSpace);
}

bool CastCreateSoulstoneAction::isUseful()
{
    Player* bot = botAI->GetBot();
    if (!bot)
        return false;

    // List of all Soulstone item IDs
    static const std::vector<uint32> soulstoneIds = {
        5232,   // Minor Soulstone
        16892,  // Lesser Soulstone
        16893,  // Soulstone
        16895,  // Greater Soulstone
        16896,  // Major Soulstone
        22116,  // Master Soulstone
        36895   // Demonic Soulstone
    };

    // Check if the bot already has any soulstone
    for (uint32 id : soulstoneIds)
    {
        if (bot->GetItemCount(id, false) > 0)
            return false;  // Already has a soulstone
    }

    // Only need to check one soulstone type for bag space (usually the highest-tier)
    ItemPosCountVec dest;
    uint32 count = 1;
    // Use the last in the list (highest tier)
    uint32 soulstoneToCreate = soulstoneIds.back();

    bool hasSpace = (bot->CanStoreNewItem(NULL_BAG, NULL_SLOT, dest, soulstoneToCreate, count) == EQUIP_ERR_OK);

    return hasSpace;
}

bool DestroySoulShardAction::Execute(Event /*event*/)
{
    // Look for the first soul shard in any bag and destroy it
    for (int i = INVENTORY_SLOT_BAG_START; i < INVENTORY_SLOT_BAG_END; ++i)
    {
        if (Bag* pBag = (Bag*)bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
        {
            for (uint32 j = 0; j < pBag->GetBagSize(); ++j)
            {
                if (Item* pItem = pBag->GetItemByPos(j))
                {
                    if (pItem->GetTemplate()->ItemId == WarlockShards::ITEM)
                    {
                        bot->DestroyItem(pItem->GetBagSlot(), pItem->GetSlot(), true);
                        return true;  // Only destroy one!
                    }
                }
            }
        }
    }
    // Also check main inventory slots (not in bags)
    for (int i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; ++i)
    {
        if (Item* pItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
        {
            if (pItem->GetTemplate()->ItemId == WarlockShards::ITEM)
            {
                bot->DestroyItem(pItem->GetBagSlot(), pItem->GetSlot(), true);
                return true;
            }
        }
    }
    return false;
}

// Checks if the target has a soulstone aura
static bool HasSoulstoneAura(Unit* unit)
{
    static const std::vector<uint32> soulstoneAuraIds = {20707, 20762, 20763, 20764, 20765, 27239, 47883};
    for (uint32 spellId : soulstoneAuraIds)
        if (unit->HasAura(spellId))
            return true;
    return false;
}

// Reservation map for soulstone targets (GUID -> reservation expiry in ms)
static std::unordered_map<ObjectGuid, uint32> soulstoneReservations;
static std::mutex soulstoneReservationsMutex;

// Helper to clean up expired reservations
void CleanupSoulstoneReservations()
{
    uint32 now = getMSTime();
    std::lock_guard<std::mutex> lock(soulstoneReservationsMutex);
    for (auto it = soulstoneReservations.begin(); it != soulstoneReservations.end();)
    {
        if (it->second <= now)
            it = soulstoneReservations.erase(it);
        else
            ++it;
    }
}

// Can raise others once it has its raise (the latest is learned at level 12)
static bool CanRaiseOthers(Player const* player)
{
    uint8 const cls = player->getClass();
    return player->GetLevel() >= 12 &&
           (cls == CLASS_PRIEST || cls == CLASS_PALADIN || cls == CLASS_SHAMAN || cls == CLASS_DRUID);
}

// Use the soulstone item with nc strategy "ss self": on the bot itself; in a dungeon party, while nobody on the map
// carries one, on the member SoulstoneRules picks (dungeons WJ20a); in a raid on that among the members without one,
// since it has several warlocks (PvE development WPE41)
bool UseSoulstoneSelfAction::Execute(Event /*event*/)
{
    std::vector<Item*> items = AI_VALUE2(std::vector<Item*>, "inventory items", "soulstone");
    if (items.empty())
        return false;

    Player* target = bot;
    Group* const group = bot->GetGroup();
    if (group && bot->GetMap()->IsDungeon())
    {
        bool const raid = bot->GetMap()->IsRaid();
        std::vector<Player*> members;
        std::vector<SoulstoneRules::Candidate> candidates;
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* const member = ref->GetSource();
            if (!member || !member->IsInWorld() || member->GetMap() != bot->GetMap())
                continue;
            if (HasSoulstoneAura(member))
            {
                if (!raid)
                    return false;
                continue;
            }
            if (member == bot || !member->IsAlive())
                continue;
            members.push_back(member);
            candidates.push_back(
                {PlayerbotAI::IsHeal(member), CanRaiseOthers(member), member->getClass() == CLASS_SHAMAN});
        }

        int const pick = SoulstoneRules::Pick(candidates);
        if (pick != SoulstoneRules::ITSELF)
            target = members[pick];
    }

    if (HasSoulstoneAura(target))
        return false;

    if (target != bot)
    {
        if (ServerFacade::instance().GetDistance2d(bot, target) >= 30.0f || !bot->IsWithinLOSInMap(target))
            return false;

        CleanupSoulstoneReservations();
        uint32 const now = getMSTime();
        std::lock_guard<std::mutex> lock(soulstoneReservationsMutex);
        if (soulstoneReservations.count(target->GetGUID()) && soulstoneReservations[target->GetGUID()] > now)
            return false;                                       // Already being soulstoned
        soulstoneReservations[target->GetGUID()] = now + 2500;  // Reserve for 2.5 seconds
    }

    bot->SetSelection(target->GetGUID());
    return UseItem(items[0], ObjectGuid::Empty, target);
}

// Use the soulstone item on the bot's master with nc strategy "ss master"
bool UseSoulstoneMasterAction::Execute(Event /*event*/)
{
    CleanupSoulstoneReservations();

    std::vector<Item*> items = AI_VALUE2(std::vector<Item*>, "inventory items", "soulstone");
    if (items.empty())
        return false;

    Player* master = botAI->GetMaster();
    if (!master || HasSoulstoneAura(master))
        return false;

    uint32 now = getMSTime();

    {
        std::lock_guard<std::mutex> lock(soulstoneReservationsMutex);
        if (soulstoneReservations.count(master->GetGUID()) && soulstoneReservations[master->GetGUID()] > now)
            return false;  // Already being soulstoned

        soulstoneReservations[master->GetGUID()] = now + 2500;  // Reserve for 2.5 seconds
    }

    float distance = ServerFacade::instance().GetDistance2d(bot, master);
    if (distance >= 30.0f)
        return false;

    if (!bot->IsWithinLOSInMap(master))
        return false;

    bot->SetSelection(master->GetGUID());
    return UseItem(items[0], ObjectGuid::Empty, master);
}

// Use the soulstone item on a tank in the group with nc strategy "ss tank"
bool UseSoulstoneTankAction::Execute(Event /*event*/)
{
    CleanupSoulstoneReservations();

    std::vector<Item*> items = AI_VALUE2(std::vector<Item*>, "inventory items", "soulstone");
    if (items.empty())
        return false;

    Player* chosenTank = nullptr;
    Group* group = bot->GetGroup();
    uint32 now = getMSTime();

    // First: Try to soulstone the main tank
    if (group)
    {
        for (Player* member : ReachRule::MembersInReach(bot))
        {
            if (member && member->IsAlive() && PlayerbotAI::IsTank(member) && PlayerbotAI::IsMainTank(member) &&
                !HasSoulstoneAura(member))
            {
                std::lock_guard<std::mutex> lock(soulstoneReservationsMutex);
                if (soulstoneReservations.count(member->GetGUID()) && soulstoneReservations[member->GetGUID()] > now)
                    continue;  // Already being soulstoned

                float distance = ServerFacade::instance().GetDistance2d(bot, member);
                if (distance < 30.0f && bot->IsWithinLOSInMap(member))
                {
                    chosenTank = member;
                    soulstoneReservations[chosenTank->GetGUID()] = now + 2500;  // Reserve for 2.5 seconds
                    break;
                }
            }
        }

        // If no main tank found, soulstone another tank
        if (!chosenTank)
        {
            for (Player* member : ReachRule::MembersInReach(bot))
            {
                if (member && member->IsAlive() && PlayerbotAI::IsTank(member) && !HasSoulstoneAura(member))
                {
                    std::lock_guard<std::mutex> lock(soulstoneReservationsMutex);
                    if (soulstoneReservations.count(member->GetGUID()) &&
                        soulstoneReservations[member->GetGUID()] > now)
                        continue;  // Already being soulstoned

                    float distance = ServerFacade::instance().GetDistance2d(bot, member);
                    if (distance < 30.0f && bot->IsWithinLOSInMap(member))
                    {
                        chosenTank = member;
                        soulstoneReservations[chosenTank->GetGUID()] = now + 2500;  // Reserve for 2.5 seconds
                        break;
                    }
                }
            }
        }
    }

    if (!chosenTank)
        return false;

    bot->SetSelection(chosenTank->GetGUID());
    return UseItem(items[0], ObjectGuid::Empty, chosenTank);
}

// Use the soulstone item on a healer in the group with nc strategy "ss healer"
bool UseSoulstoneHealerAction::Execute(Event /*event*/)
{
    CleanupSoulstoneReservations();

    std::vector<Item*> items = AI_VALUE2(std::vector<Item*>, "inventory items", "soulstone");
    if (items.empty())
        return false;

    Player* healer = nullptr;
    Group* group = bot->GetGroup();
    uint32 now = getMSTime();
    if (group)
    {
        for (Player* member : ReachRule::MembersInReach(bot))
        {
            if (member && member->IsAlive() && PlayerbotAI::IsHeal(member) && !HasSoulstoneAura(member))
            {
                {
                    std::lock_guard<std::mutex> lock(soulstoneReservationsMutex);
                    if (soulstoneReservations.count(member->GetGUID()) &&
                        soulstoneReservations[member->GetGUID()] > now)
                        continue;  // Already being soulstoned

                    float distance = ServerFacade::instance().GetDistance2d(bot, member);
                    if (distance < 30.0f && bot->IsWithinLOSInMap(member))
                    {
                        healer = member;
                        soulstoneReservations[healer->GetGUID()] = now + 2500;  // Reserve for 2.5 seconds
                        break;
                    }
                }
            }
        }
    }

    if (!healer)
        return false;

    bot->SetSelection(healer->GetGUID());
    return UseItem(items[0], ObjectGuid::Empty, healer);
}

const std::vector<uint32> CastCreateFirestoneAction::firestoneSpellIds = {
    60220,  // Create Firestone (Rank 7)
    60219,  // Rank 6
    27250,  // Rank 5
    17953,  // Rank 4
    17952,  // Rank 3
    17951,  // Rank 2
    6366    // Rank 1
};

CastCreateFirestoneAction::CastCreateFirestoneAction(PlayerbotAI* botAI)
    : CastBuffSpellAction(botAI, "create firestone")
{
}

bool CastCreateFirestoneAction::Execute(Event /*event*/)
{
    for (uint32 spellId : firestoneSpellIds)
    {
        if (bot->HasSpell(spellId))
            return botAI->CastSpell(spellId, bot);
    }
    return false;
}

bool CastCreateFirestoneAction::isUseful()
{
    for (uint32 spellId : firestoneSpellIds)
    {
        if (bot->HasSpell(spellId))
            return true;
    }
    return false;
}

bool CastSummonPetAction::isUseful()
{
    uint32 const spell = WarlockPetSummonSpell(botAI);
    return spell && botAI->CanCastSpell(spell, bot);
}

bool CastSummonPetAction::Execute(Event /*event*/)
{
    uint32 const spell = WarlockPetSummonSpell(botAI);
    return spell && botAI->CastSpell(spell, bot);
}
