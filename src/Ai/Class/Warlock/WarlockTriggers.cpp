/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "WarlockTriggers.h"

#include "BotMotion.h"
#include "FoodActions.h"
#include "GenericTriggers.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "TargetValue.h"
#include "WarlockPetRule.h"
#include "WarlockShards.h"
#include "WarlockTap.h"

uint32 GetSoulShardCount(Player* bot)
{
    return bot->GetItemCount(WarlockShards::ITEM, false);  // false = only bags
}

// List of all Soulstone item IDs
static const std::vector<uint32> soulstoneItemIds = {
    5232,   // Minor Soulstone
    16892,  // Lesser Soulstone
    16893,  // Soulstone
    16895,  // Greater Soulstone
    16896,  // Major Soulstone
    22116,  // Master Soulstone
    36895   // Demonic Soulstone
};

uint32 GetSoulstoneCount(Player* bot)
{
    uint32 count = 0;
    for (uint32 id : soulstoneItemIds)
        count += bot->GetItemCount(id, false);  // false = only bags
    return count;
}

bool SpellstoneTrigger::IsActive() { return BuffTrigger::IsActive() && AI_VALUE2(uint32, "item count", getName()) > 0; }

bool FirestoneTrigger::IsActive() { return BuffTrigger::IsActive() && AI_VALUE2(uint32, "item count", getName()) > 0; }

bool WarlockConjuredItemTrigger::IsActive()
{
    return ItemCountTrigger::IsActive() && AI_VALUE2(uint32, "item count", "soul shard") > 0;
}

bool OutOfSoulShardsTrigger::IsActive() { return GetSoulShardCount(botAI->GetBot()) == 0; }

bool TooManySoulShardsTrigger::IsActive() { return WarlockShards::TooMany(GetSoulShardCount(botAI->GetBot())); }

bool OutOfSoulstoneTrigger::IsActive() { return GetSoulstoneCount(botAI->GetBot()) == 0; }

// The best armor the bot knows is missing (KC.41): Fel Armor, else Demon Armor, else Demon Skin; a lesser armor on the
// bot is upgraded
bool DemonArmorTrigger::IsActive()
{
    Unit* target = GetTarget();
    for (char const* armor : {"fel armor", "demon armor", "demon skin"})
        if (AI_VALUE2(uint32, "spell id", armor))
            return !botAI->HasAura(armor, target);
    return false;
}

bool SoulLinkTrigger::IsActive()
{
    Unit* target = GetTarget();
    return !botAI->HasAura("soul link", target);
}

bool UnendingBreathTrigger::IsActive()
{
    return BuffTrigger::IsActive() && BotMotion::WantsBreathing(*botAI, AI_VALUE2(bool, "swimming", "self target"));
}

bool UnendingBreathOnPartyTrigger::IsActive()
{
    return BuffOnPartyTrigger::IsActive() &&
           BotMotion::WantsBreathing(*botAI, AI_VALUE2(bool, "swimming", "self target"));
}

// The Demonology melee state holds only in a group; solo the bot stays a caster in Metamorphosis (KC.38)
bool ImmolationAuraActiveTrigger::IsActive() { return bot->GetGroup() && HasAuraTrigger::IsActive(); }

bool DecimationTrigger::IsActive()
{
    Aura* aura = botAI->GetAura(getName(), GetTarget(), false, true);
    return aura && aura->GetDuration() > 3000;
}

// Checks if the bot's mana is below 85% and health is above the tap's bound (KC.33); no rest with a drink (AX18)
bool LifeTapTrigger::IsActive()
{
    bool const rests = RestToFullAction::Rests(botAI);
    return WarlockTap::UpkeepDue(AI_VALUE2(uint8, "health", "self target"), sPlayerbotAIConfig.MediumHealth,
                                 AI_VALUE2(bool, "has mana", "self target"), AI_VALUE2(uint8, "mana", "self target"),
                                 rests, rests && RestToFullAction::CanDrink(botAI, bot));
}

struct WarlockPetDef
{
    char const* strategy;      // the hand-set pet's strategy ("imp", "voidwalker", ...)
    uint32 spellId;            // the summon spell
    uint32 npcEntry;           // the summoned pet's creature entry
    WarlockPetRule::Pet kind;  // the pet in the rule's terms
};

static WarlockPetDef const pets[] = {{"imp", 688, 416, WarlockPetRule::Pet::Imp},
                                     {"voidwalker", 697, 1860, WarlockPetRule::Pet::Voidwalker},
                                     {"succubus", 712, 1863, WarlockPetRule::Pet::Succubus},
                                     {"felhunter", 691, 417, WarlockPetRule::Pet::Felhunter},
                                     {"felguard", 30146, 17252, WarlockPetRule::Pet::Felguard}};

static WarlockPetDef const* PetDefOf(WarlockPetRule::Pet kind)
{
    for (WarlockPetDef const& pd : pets)
        if (pd.kind == kind)
            return &pd;
    return nullptr;
}

static bool TakesShard(SpellInfo const* spellInfo)
{
    for (uint32 i = 0; i < MAX_SPELL_REAGENTS; ++i)
        if (spellInfo->Reagent[i] > 0 && spellInfo->Reagent[i] == WarlockShards::ITEM)
            return true;
    return false;
}

// The pet's spell known, a shard where the spell takes one, the mana for the cast (KC.34, KC11d-1)
static bool PetSummonable(Player* bot, WarlockPetDef const* pd)
{
    if (!pd)
        return false;
    SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(pd->spellId);
    if (!spellInfo || !bot->HasSpell(pd->spellId))
        return false;

    int32 const cost = spellInfo->CalcPowerCost(bot, spellInfo->GetSchoolMask());
    return WarlockPetRule::Summonable(true, TakesShard(spellInfo), GetSoulShardCount(bot), bot->GetPower(POWER_MANA),
                                      cost > 0 ? static_cast<uint32>(cost) : 0);
}

// The pet the bot wants, out or not (None: no summon is the bot's)
static WarlockPetRule::Pet WantedPet(PlayerbotAI* botAI)
{
    Player* bot = botAI->GetBot();
    WarlockPetRule::Facts facts;

    // A hand-set pet strategy wins (the pet strategies are siblings, so at most one is on); without one the rule's
    // strategy `pet choice` decides; without either no summon is the bot's
    bool handSet = false;
    for (WarlockPetDef const& pd : pets)
        if (botAI->HasStrategy(pd.strategy, BOT_STATE_NON_COMBAT))
        {
            if (handSet)
                return WarlockPetRule::Pet::None;
            handSet = true;
            facts.handSet = pd.kind;
        }
    if (!handSet && !botAI->HasStrategy("pet choice", BOT_STATE_NON_COMBAT))
        return WarlockPetRule::Pet::None;

    facts.level = bot->GetLevel();
    facts.tab = botAI->HasStrategy("affli", BOT_STATE_COMBAT)    ? WarlockPetRule::Tab::Affliction
                : botAI->HasStrategy("destro", BOT_STATE_COMBAT) ? WarlockPetRule::Tab::Destruction
                                                                 : WarlockPetRule::Tab::Demonology;
    facts.grouped = bot->GetGroup() != nullptr;
    facts.amongPlayers = bot->InBattleground();
    for (WarlockPetDef const& pd : pets)
        facts.knows[static_cast<size_t>(pd.kind)] = bot->HasSpell(pd.spellId);
    return WarlockPetRule::PetFor(facts);
}

bool WarlockPetTakesShard(PlayerbotAI* botAI)
{
    WarlockPetDef const* wanted = PetDefOf(WantedPet(botAI));
    SpellInfo const* spellInfo = wanted ? sSpellMgr->GetSpellInfo(wanted->spellId) : nullptr;
    return spellInfo && botAI->GetBot()->HasSpell(wanted->spellId) && TakesShard(spellInfo);
}

uint32 WarlockPetSummonSpell(PlayerbotAI* botAI)
{
    Player* bot = botAI->GetBot();
    WarlockPetRule::Pet const wanted = WantedPet(botAI);
    if (wanted == WarlockPetRule::Pet::None)
        return 0;

    // The pet out; one that is none of the five (an enslaved demon) stays
    WarlockPetRule::Pet out = WarlockPetRule::Pet::None;
    Pet* pet = bot->GetPet();
    if (pet)
    {
        CreatureTemplate const* ct = pet->GetCreatureTemplate();
        WarlockPetDef const* found = nullptr;
        for (WarlockPetDef const& pd : pets)
            if (ct && ct->Entry == pd.npcEntry)
                found = &pd;
        if (!found)
            return 0;
        out = found->kind;
    }

    WarlockPetRule::Pet const summon =
        WarlockPetRule::SummonFor(wanted, out, pet != nullptr, PetSummonable(bot, PetDefOf(wanted)),
                                  PetSummonable(bot, PetDefOf(WarlockPetRule::Pet::Imp)));
    WarlockPetDef const* summonDef = PetDefOf(summon);
    return summonDef ? summonDef->spellId : 0;
}

// The pet out is not the one the bot wants (the hand-set pet or the rule's), and the wanted one can be summoned: a
// pet that cannot be summoned leaves the pet out, which ends the retry loop (KC.34)
bool WrongPetTrigger::IsActive() { return botAI->GetBot()->GetPet() && WarlockPetSummonSpell(botAI) != 0; }
