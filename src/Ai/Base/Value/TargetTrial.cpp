/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "TargetTrial.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>

#include "Log.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "ReachRule.h"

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
}  // namespace

// Read once a server start: the table never changes under the map threads
TargetTrial::Variant const& TargetTrial::Of(PlayerbotAI* botAI)
{
    static Table const table = Load();
    uint32 index = 0;
    for (uint32 bit = 0; bit < 5; ++bit)
        if (botAI->TacticEnabledHere(static_cast<TacticId>(static_cast<uint32>(TacticId::TargetV1) + bit)))
            index |= 1u << bit;
    return table[index];
}

float TargetTrial::Extra(PlayerbotAI* botAI, Variant const& v, Unit* unit)
{
    Player* const enemy = unit->ToPlayer();
    if (!enemy)
        return 0.0f;

    Player* const bot = botAI->GetBot();
    bool const melee = PlayerbotAI::IsMelee(bot);
    float extra = 0.0f;
    if (PlayerbotAI::IsHeal(enemy))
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
    return extra;
}

uint32 TargetTrial::Held(PlayerbotAI* botAI, uint32 changedMs)
{
    float const hold = Of(botAI).hold;
    return hold <= 0.0f ? TargetRules::HOLD_MS
                        : static_cast<uint32>(std::min(static_cast<float>(changedMs) * 3.0f / hold, 1.0e9f));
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
