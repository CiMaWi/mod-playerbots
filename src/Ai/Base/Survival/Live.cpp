/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Live.h"

#include <algorithm>
#include <array>
#include <memory>
#include <string>

#include "HealRules.h"
#include "ItemUsable.h"
#include "ObjectAccessor.h"
#include "PartyMemberToHeal.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "Spell.h"
#include "Timer.h"

namespace Live
{
namespace
{
constexpr std::uint32_t KEPT_MS = 250;

// The window of a player who is no bot; a bot's is in its BotUsable
struct HumanWindow : DataMap::Base
{
    LiveRules::LossWindow loss;
};

std::string const HUMAN_WINDOW_KEY = "playerbots.live";

LiveRules::Loss LossOf(Player const* player, std::uint32_t nowMs)
{
    if (PlayerbotAI const* const playerAI = GET_PLAYERBOT_AI(const_cast<Player*>(player)))
        return playerAI->botUsable ? playerAI->botUsable->loss.Read(nowMs) : LiveRules::Loss{};
    HumanWindow const* const window = player->CustomData.Get<HumanWindow>(HUMAN_WINDOW_KEY);
    return window ? window->loss.Read(nowMs) : LiveRules::Loss{};
}

float StrengthOf(Unit* attacker, Unit const* unit)
{
    return HealRules::AttackerStrength(ItemUse::RankOfUnit(attacker), attacker->GetLevel(), unit->GetLevel());
}

// The strength of the enemies on a unit: whose victim it is, and the players whose cast aims at it
float StrengthOn(Unit* unit)
{
    float strength = 0.0f;
    for (Unit* const attacker : unit->getAttackers())
        if (attacker && attacker->IsAlive() && !attacker->IsPlayer())
            strength += StrengthOf(attacker, unit);
    for (auto const& [guid, ref] : unit->GetCombatManager().GetPvPCombatRefs())
    {
        Unit* const other = ref ? ref->GetOther(unit) : nullptr;
        if (other && other->IsPlayer() && other->IsAlive() && !other->HasUnitState(UNIT_STATE_CONTROLLED) &&
            AimedAt(other) == unit)
            strength += StrengthOf(other, unit);
    }
    return strength;
}

// A reading with what its liveS is made of; `healed`: liveS stands
struct Entry
{
    HealedReading reading;
    float health = 0.0f;
    float lossShare = 0.0f;
    bool healed = true;
};

Entry Read(PlayerbotAI* botAI, Unit* unit, std::uint32_t nowMs)
{
    Entry entry;
    HealedReading& reading = entry.reading;
    Player* const bot = botAI->GetBot();
    if (!unit->IsInWorld() || !unit->IsInMap(bot))
        return entry;
    if (unit == bot)
    {
        ItemUse::FightDanger const& own = ItemUse::GetFightDanger(botAI);
        reading.known = true;
        reading.liveS = own.liveS;
        reading.burstS = own.burstS;
        reading.loss = LossOf(bot, nowMs);
        return entry;
    }
    if (!bot->IsFriendlyTo(unit) && !(bot->CanSeeOrDetect(unit) && PartyMemberValue::CastSees(bot, unit)))
        return entry;

    reading.known = true;
    Player const* const player = unit->ToPlayer();
    if (player)
        reading.loss = LossOf(player, nowMs);

    LiveRules::Threat threat;
    threat.on = StrengthOn(unit);
    threat.healthPct = unit->GetHealthPct();
    threat.hit = reading.loss.measured;
    // the fight's age is the unit's own when it is a bot, else the asker's: they fight side by side
    PlayerbotAI const* const unitAI = player ? GET_PLAYERBOT_AI(const_cast<Player*>(player)) : nullptr;
    ItemUse::BotUsable const* const usable = unitAI && unitAI->botUsable && unitAI->botUsable->playerFight.On()
                                                 ? unitAI->botUsable.get()
                                                 : botAI->botUsable.get();
    if (usable)
    {
        threat.fightAgeMs = usable->playerFight.AgeMs(nowMs);
        threat.hit = threat.hit || (usable != botAI->botUsable.get() && usable->playerFight.Hit());
    }

    float const full = static_cast<float>(std::max<uint32>(unit->GetMaxHealth(), 1));
    entry.health = static_cast<float>(unit->GetHealth()) / full;
    float const measured = reading.loss.measured ? std::min(reading.loss.perSecond / full, 1.0f) : 0.0f;
    entry.lossShare = LiveRules::LossShare(measured, threat);
    entry.healed = false;
    reading.burstS = LiveRules::Seconds(entry.health, entry.lossShare);
    return entry;
}

void Heal(PlayerbotAI* botAI, Unit* unit, Entry& entry)
{
    if (entry.healed)
        return;
    entry.healed = true;
    entry.reading.liveS =
        LiveRules::SecondsHealed(entry.health, entry.lossShare, PartyMemberToHeal::LandingAt(botAI, unit));
}
}  // namespace

// The last readings of one bot, a slot per unit by its counter: two units of one slot only read each other out
struct Kept
{
    struct Slot
    {
        ObjectGuid unit;
        std::uint32_t ms = 0;
        Entry entry;
    };
    std::array<Slot, 64> slots;
};

namespace
{
Entry* KeptOf(PlayerbotAI* botAI, Unit* unit)
{
    std::uint32_t const nowMs = getMSTime();
    std::shared_ptr<Kept>& kept = botAI->botUsable->liveKept;
    if (!kept)
        kept = std::make_shared<Kept>();
    Kept::Slot& slot = kept->slots[unit->GetGUID().GetCounter() % kept->slots.size()];
    if (slot.unit != unit->GetGUID() || nowMs - slot.ms >= KEPT_MS)
    {
        slot.entry = Read(botAI, unit, nowMs);
        slot.unit = unit->GetGUID();
        slot.ms = nowMs;
    }
    return &slot.entry;
}
}  // namespace

Reading Unhealed(PlayerbotAI* botAI, Unit* unit)
{
    if (!botAI || !unit)
        return Reading{};
    return botAI->botUsable ? KeptOf(botAI, unit)->reading : Read(botAI, unit, getMSTime()).reading;
}

HealedReading Of(PlayerbotAI* botAI, Unit* unit)
{
    if (!botAI || !unit)
        return HealedReading{};
    Entry fresh;
    Entry& entry = botAI->botUsable ? *KeptOf(botAI, unit) : (fresh = Read(botAI, unit, getMSTime()));
    Heal(botAI, unit, entry);
    return entry.reading;
}

bool FightsPlayers(Unit const* unit)
{
    return unit && !const_cast<Unit*>(unit)->GetCombatManager().GetPvPCombatRefs().empty();
}

Unit* AimedAt(Unit const* enemy)
{
    for (CurrentSpellTypes const type : {CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL})
        if (Spell const* const spell = enemy->GetCurrentSpell(type))
            if (Unit* const target = ObjectAccessor::GetUnit(*enemy, spell->m_targets.GetUnitTargetGUID()))
                return target;
    return enemy->GetVictim();
}

bool CastsHeal(Unit const* unit)
{
    if (!unit)
        return false;
    for (CurrentSpellTypes const type : {CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL})
        if (Spell const* const spell = unit->GetCurrentSpell(type))
            if (PartyMemberToHeal::Heals(spell->GetSpellInfo()))
                return true;
    return false;
}

void NoteDamage(Player* victim, std::uint32_t damage, std::uint32_t absorbed, bool physical)
{
    if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(victim))
    {
        ItemUse::NoteDamageTaken(botAI, damage, absorbed, physical);
        return;
    }
    // a human's is read only against players
    if (FightsPlayers(victim))
        victim->CustomData.GetDefault<HumanWindow>(HUMAN_WINDOW_KEY)
            ->loss.Add(getMSTime(), damage + absorbed, physical);
}
}  // namespace Live
