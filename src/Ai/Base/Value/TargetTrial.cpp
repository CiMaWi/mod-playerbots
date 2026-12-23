/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "TargetTrial.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>

#include "DispelFacts.h"
#include "Log.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "StringFormat.h"
#include "ReachRule.h"
#include "SpellAuraDefines.h"
#include "SpellInfo.h"

namespace
{
using TargetTrial::Variant;
using Table = std::array<Variant, 32>;

Table Load()
{
    Table table;
    for (Variant& variant : table)
        variant.weights.mate = variant.weights.moreMates = variant.weights.burst = 0.0f;
    char const* const path = std::getenv("TARGET_TRIALS");
    if (!path)
        return table;

    std::ifstream file(path);
    std::string line;
    while (std::getline(file, line))
    {
        std::istringstream words(line);
        uint32 index = 0;
        if (!(words >> index) || index >= table.size())
            continue;
        Variant& v = table[index];
        std::map<std::string, float*> const keys = {{"missing", &v.weights.missing},
                                                    {"low", &v.weights.low},
                                                    {"reach", &v.weights.reach},
                                                    {"healed", &v.weights.healed},
                                                    {"guard", &v.weights.guard},
                                                    {"current", &v.weights.current},
                                                    {"mate", &v.weights.mate},
                                                    {"moreMates", &v.weights.moreMates},
                                                    {"burst", &v.weights.burst},
                                                    {"matesTop", &v.weights.matesTop},
                                                    {"healerM", &v.healerM},
                                                    {"healerR", &v.healerR},
                                                    {"armorM", &v.armorM},
                                                    {"armorR", &v.armorR},
                                                    {"casterM", &v.casterM},
                                                    {"casterR", &v.casterR},
                                                    {"poolM", &v.poolM},
                                                    {"poolR", &v.poolR},
                                                    {"onMe", &v.onMe},
                                                    {"onHealer", &v.onHealer},
                                                    {"hold", &v.hold},
                                                    {"ehp", &v.ehp},
                                                    {"teamEhp", &v.teamEhp},
                                                    {"teamReach", &v.teamReach},
                                                    {"held", &v.held},
                                                    {"press", &v.press},
                                                    {"lust", &v.lust},
                                                    {"gap", &v.gap},
                                                    {"worth", &v.worth},
                                                    {"healer", &v.weights.healer},
                                                    {"tough", &v.weights.tough},
                                                    {"seen", &v.seen},
                                                    {"redot", &v.redot},
                                                    {"life", &v.life},
                                                    {"totem", &v.totem},
                                                    {"totemFree", &v.totemFree},
                                                    {"totemHeal", &v.totemHeal},
                                                    {"pet", &v.pet},
                                                    {"petLock", &v.petLock},
                                                    {"pressed", &v.pressed},
                                                    {"quiet", &v.quiet}};
        std::string word;
        while (words >> word)
        {
            std::size_t const at = word.find('=');
            auto const key = keys.find(word.substr(0, at));
            if (at == std::string::npos || key == keys.end())
                LOG_ERROR("playerbots", "TARGET_TRIALS: '{}' in variant {} is unknown", word, index);
            else
                *key->second = std::strtof(word.c_str() + at + 1, nullptr);
        }
        LOG_INFO("playerbots", "TARGET_TRIALS: variant {}: {}", index, line);
    }
    return table;
}

float ArmorShare(Unit const* unit)
{
    switch (unit->getClass())
    {
        case CLASS_MAGE:
        case CLASS_WARLOCK:
        case CLASS_PRIEST:
            return 0.0f;
        case CLASS_ROGUE:
        case CLASS_DRUID:
            return 0.33f;
        case CLASS_HUNTER:
        case CLASS_SHAMAN:
            return 0.67f;
        default:
            return 1.0f;
    }
}

// Health through armour for a physical attacker of level 80, plain health for a caster, in 10000
float Effective(Player* attacker, Player* enemy)
{
    float const health = static_cast<float>(enemy->GetHealth()) / 10000.0f;
    if (PlayerbotAI::IsCaster(attacker))
        return health;
    return health * (1.0f + static_cast<float>(enemy->GetArmor()) / 15232.5f);
}

float Way(Player* attacker, Player* enemy)
{
    return std::clamp((attacker->GetDistance(enemy) - (PlayerbotAI::IsRanged(attacker) ? 30.0f : 3.0f)) / 7.0f, 0.0f, 10.0f);
}
}  // namespace

// Read once a server start: the table never changes under the map threads
TargetTrial::Variant const& TargetTrial::Of(PlayerbotAI* botAI)
{
    static Table const table = Load();
    uint32 index = 0;
    for (uint32 bit = 0; bit < 3; ++bit)
        if (botAI->TacticEnabledHere(static_cast<TacticId>(static_cast<uint32>(TacticId::TargetV1) + bit)))
            index |= 1u << bit;
    return table[index];
}

float TargetTrial::Extra(PlayerbotAI* botAI, Variant const& v, Unit* unit, bool healer)
{
    Player* const enemy = unit->ToPlayer();
    if (!enemy)
        return v.pet + (unit->GetOwner() && unit->GetOwner()->getClass() == CLASS_WARLOCK ? v.petLock : 0.0f);

    Player* const bot = botAI->GetBot();
    bool const melee = PlayerbotAI::IsMelee(bot);
    float extra = 0.0f;
    if (v.seen > 0.0f ? healer : PlayerbotAI::IsHeal(enemy))
        extra += melee ? v.healerM : v.healerR;
    else if (PlayerbotAI::IsRanged(enemy))
        extra += melee ? v.casterM : v.casterR;
    extra += (melee ? v.armorM : v.armorR) * ArmorShare(enemy);
    extra += (melee ? v.poolM : v.poolR) * static_cast<float>(enemy->GetHealth()) / 10000.0f;
    Unit const* const victim = enemy->GetVictim();
    ObjectGuid const selected = enemy->GetTarget();
    if (v.onMe != 0.0f && (victim == bot || selected == bot->GetGUID()))
        extra += v.onMe;
    if (v.onHealer != 0.0f)
        for (Player* member : ReachRule::MembersInReach(bot))
            if (member != bot && (victim == member || selected == member->GetGUID()) && PlayerbotAI::IsHeal(member))
                extra += v.onHealer;
    if (v.ehp != 0.0f)
        extra += v.ehp * Effective(bot, enemy);
    if (v.held != 0.0f && enemy->HasUnitState(UNIT_STATE_STUNNED) && !enemy->HasBreakableByDamageCrowdControlAura())
        extra += v.held;
    if (v.teamEhp != 0.0f || v.teamReach != 0.0f)
    {
        float health = 0.0f;
        float way = 0.0f;
        uint32 dealers = 0;
        for (Player* member : ReachRule::MembersInReach(bot))
        {
            if (!member->IsAlive() || !PlayerbotAI::IsDps(member))
                continue;
            ++dealers;
            health += Effective(member, enemy);
            way += Way(member, enemy);
        }
        if (dealers)
            extra += (v.teamEhp * health + v.teamReach * way) / static_cast<float>(dealers);
    }
    return extra;
}

// How often the seen healer is the one by talents; to the log once in 20000
void TargetTrial::Compare(Player const* enemy, bool healer, bool byBar)
{
    static std::array<std::atomic<uint32>, 8 * 12> counts;
    static std::atomic<uint32> all{0};
    bool const real = PlayerbotAI::IsHeal(const_cast<Player*>(enemy));
    ++counts[enemy->getClass() * 8 + byBar * 4 + real * 2 + healer];
    if (++all % 20000)
        return;
    std::string line;
    for (uint32 i = 0; i < counts.size(); ++i)
        if (uint32 const n = counts[i])
            line += Acore::StringFormat(" c{}{}{}{}:{}", i / 8, i & 4 ? "bar" : "", i & 2 ? "H" : "d", i & 1 ? "=H" : "=d", n);
    LOG_INFO("playerbots", "TARGET_TRIALS healers:{}", line);
}

float TargetTrial::Press(PlayerbotAI* botAI) { return Of(botAI).press; }

float TargetTrial::Lust(PlayerbotAI* botAI) { return Of(botAI).lust; }

uint32 TargetTrial::Held(PlayerbotAI* botAI, uint32 changedMs)
{
    float const hold = Of(botAI).hold;
    return hold <= 0.0f ? TargetRules::HOLD_MS
                        : static_cast<uint32>(std::min(static_cast<float>(changedMs) * 3.0f / hold, 1.0e9f));
}

bool TargetTrial::Worth(PlayerbotAI* botAI) { return Of(botAI).worth > 0.0f; }

float TargetTrial::LifeShare(PlayerbotAI* botAI, float rule)
{
    float const life = Of(botAI).life;
    return life > 0.0f ? life : rule;
}

bool TargetTrial::Quiet(PlayerbotAI* botAI) { return Of(botAI).quiet > 0.0f; }

bool TargetTrial::MayMark(PlayerbotAI* botAI, Unit* target)
{
    struct Mark
    {
        ObjectGuid target;
        uint32 ms = 0;
    };
    static std::mutex lock;
    static std::map<ObjectGuid, Mark> marks;
    std::lock_guard<std::mutex> const guard(lock);
    Mark& mark = marks[botAI->GetBot()->GetGUID()];
    uint32 const now = getMSTime();
    uint32 const since = getMSTimeDiff(mark.ms, now);
    if (mark.target == target->GetGUID() && since < 20000)
        return since < 2000;
    mark = {target->GetGUID(), now};
    return true;
}

namespace
{
std::mutex dispelLock;
std::map<ObjectGuid, uint32> dispels;  // each bot's last one

bool Counts(SpellInfo const* info)
{
    return info && (info->HasEffect(SPELL_EFFECT_DISPEL) || info->HasEffect(SPELL_EFFECT_STEAL_BENEFICIAL_BUFF) ||
                    info->HasAura(SPELL_AURA_RANGED_ATTACK_POWER_ATTACKER_BONUS));
}
}  // namespace

bool TargetTrial::MayDispel(PlayerbotAI* botAI, SpellInfo const* info, Unit* target)
{
    if (Of(botAI).pressed > 0.0f && Counts(info) && target && target->IsHostileTo(botAI->GetBot()))
    {
        Player* const bot = botAI->GetBot();
        bool const pressed = std::any_of(bot->getAttackers().begin(), bot->getAttackers().end(),
                                         [bot](Unit const* attacker)
                                         {
                                             Player const* const enemy = attacker->ToPlayer();
                                             return enemy && PlayerbotAI::IsMelee(const_cast<Player*>(enemy)) &&
                                                    bot->IsWithinDist(enemy, 8.0f);
                                         });
        if (pressed)
        {
            for (SpellEffectInfo const& effect : info->Effects)
                if (effect.IsEffect(SPELL_EFFECT_DISPEL) &&
                    DispelFacts::WorstTier(botAI, target, effect.MiscValue) == DispelRules::Tier::Control)
                    return true;
            return false;
        }
    }
    float const gap = Of(botAI).gap;
    if (gap <= 0.0f || !Counts(info))
        return true;
    {
        std::lock_guard<std::mutex> const guard(dispelLock);
        auto const last = dispels.find(botAI->GetBot()->GetGUID());
        if (last == dispels.end() || getMSTimeDiff(last->second, getMSTime()) >= static_cast<uint32>(gap * 1000.0f))
            return true;
    }
    for (SpellEffectInfo const& effect : info->Effects)
        if (effect.IsEffect(SPELL_EFFECT_DISPEL) &&
            DispelFacts::WorstTier(botAI, target, effect.MiscValue) == DispelRules::Tier::Control)
            return true;
    return false;
}

void TargetTrial::NoteCast(PlayerbotAI* botAI, SpellInfo const* info)
{
    if (Of(botAI).gap <= 0.0f || !Counts(info))
        return;
    std::lock_guard<std::mutex> const guard(dispelLock);
    dispels[botAI->GetBot()->GetGUID()] = getMSTime();
}
