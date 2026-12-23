/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ControlTrial.h"

#include <array>
#include <atomic>
#include <cstdlib>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>

#include "AiObjectContext.h"
#include "ArenaCc.h"
#include "BotTactics.h"
#include "Errors.h"
#include "Log.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "ReachRule.h"
#include "Tune.h"

namespace
{
using ControlTrial::Variant;
using Table = std::array<Variant, 128>;

Table Load()
{
    Table table;
    char const* const path = std::getenv("LAB_CONTROL_TRIALS");
    if (!path)
        return table;

    std::ifstream file(path);
    ASSERT(file.good(), "LAB_CONTROL_TRIALS: {} cannot be read", path);
    std::string line;
    while (std::getline(file, line))
    {
        std::istringstream words(line);
        uint32 index = 0;
        if (!(words >> index) || index >= table.size())
            continue;
        Variant& v = table[index];
        std::map<std::string, float*> const keys = {
            {"pick", &v.pick},         {"healer", &v.healer},     {"healKill", &v.healKill}, {"killPct", &v.killPct},
            {"caster", &v.caster},     {"melee", &v.melee},       {"casting", &v.casting},   {"peel", &v.peel},
            {"peelHeal", &v.peelHeal}, {"pool", &v.pool},         {"hurt", &v.hurt},         {"mates", &v.mates},
            {"dist", &v.dist},         {"floor", &v.floor},       {"claims", &v.claims},     {"chain", &v.chain},
            {"dotGuard", &v.dotGuard}, {"aoeGuard", &v.aoeGuard}, {"petOff", &v.petOff},     {"exclAll", &v.exclAll},
            {"minMs", &v.minMs},       {"keepMs", &v.keepMs},     {"own", &v.own},           {"irank", &v.irank},
            {"ihurt", &v.ihurt},       {"idr", &v.idr},           {"ihold", &v.ihold},       {"patient", &v.patient},
            {"irows", &v.irows},       {"ifirst", &v.ifirst},     {"ibreak", &v.ibreak},     {"bfree", &v.bfree},
            {"burst", &v.burst},       {"solid", &v.solid},       {"maxCast", &v.maxCast},   {"selfHp", &v.selfHp},
            {"dheal", &v.dheal},       {"arms", &v.arms},         {"killStun", &v.killStun}, {"refit", &v.refit},
            {"stay", &v.stay},         {"silKill", &v.silKill},   {"nodelay", &v.nodelay},   {"offgcd", &v.offgcd},
            {"selfAny", &v.selfAny}};
        std::string word;
        while (words >> word)
        {
            std::size_t const at = word.find('=');
            auto const key = keys.find(word.substr(0, at));
            char* end = nullptr;
            float const number = at == std::string::npos ? 0.0f : std::strtof(word.c_str() + at + 1, &end);
            ASSERT(end && end != word.c_str() + at + 1 && !*end && key != keys.end(),
                   "LAB_CONTROL_TRIALS: '{}' in variant {} cannot be read", word, index);
            *key->second = number;
        }
        LOG_INFO("playerbots", "LAB_CONTROL_TRIALS: variant {}: {}", index, line);
    }
    return table;
}

// The big offensive cooldowns, seen as auras
bool Bursts(Unit* unit)
{
    static constexpr uint32 AURAS[] = {31884, 1719,  12292, 2825,  32182, 12042, 12472, 19574, 34471, 3045,  13750,
                                       51690, 51713, 47241, 50334, 49016, 16166, 64701, 11129, 49028, 48505, 10060};
    for (uint32 const id : AURAS)
        if (unit->HasAura(id))
            return true;
    return false;
}

bool Attacks(Unit* enemy, Player* member)
{
    return enemy->GetVictim() == member || enemy->GetTarget() == member->GetGUID();
}

template <typename Visit>
void ForEachMate(Player* bot, Visit&& visit)
{
    bool own = false;
    for (Player* member : ReachRule::MembersInReach(bot))
    {
        own = own || member == bot;
        if (member->IsAlive())
            visit(member);
    }
    if (!own)
        visit(bot);
}
}  // namespace

// Read once a server start: the table never changes under the map threads
ControlTrial::Variant const& ControlTrial::Of(PlayerbotAI* botAI)
{
    static Table const table = Load();
    static bool const loaded = Loaded();
    uint32 index = 0;
    if (loaded)
        for (uint32 bit = 0; bit < 7; ++bit)
            if (botAI->TacticEnabledHere(static_cast<TacticId>(static_cast<uint32>(TacticId::ControlV1) + bit)))
                index |= 1u << bit;
    return table[index];
}

bool ControlTrial::Loaded() { return std::getenv("LAB_CONTROL_TRIALS") != nullptr; }

bool ControlTrial::KillOpen(PlayerbotAI* botAI, Variant const& v, Unit* besides)
{
    for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("fight enemies")->Get())
    {
        Unit* const unit = botAI->GetUnit(guid);
        if (unit && unit != besides && unit->IsPlayer() && unit->IsAlive() && unit->GetHealthPct() <= v.killPct)
            return true;
    }
    return false;
}

float ControlTrial::Score(PlayerbotAI* botAI, Variant const& v, Unit* unit, bool killOpen)
{
    Player* const bot = botAI->GetBot();
    float score = v.pool * static_cast<float>(unit->GetMaxHealth()) / 10000.0f;
    score += v.hurt * (100.0f - unit->GetHealthPct()) / 100.0f;
    score += v.dist * bot->GetDistance(unit) / 10.0f;
    if (unit->IsNonMeleeSpellCast(false))
        score += v.casting;
    if (v.burst != 0.0f && Bursts(unit))
        score += v.burst;
    if (Player* const enemy = unit->ToPlayer())
    {
        if (PlayerbotAI::IsHeal(enemy))
            score += v.healer + (killOpen ? v.healKill : 0.0f);
        else
            score += PlayerbotAI::IsRanged(enemy) ? v.caster : v.melee;
    }
    ForEachMate(bot,
                [&](Player* member)
                {
                    if (v.mates != 0.0f && member != bot && member->GetTarget() == unit->GetGUID())
                        score += v.mates;
                    if (Attacks(unit, member) && !PlayerbotAI::IsHeal(unit->ToPlayer() ? unit->ToPlayer() : member))
                    {
                        score += v.peel * (100.0f - member->GetHealthPct()) / 100.0f;
                        if (PlayerbotAI::IsHeal(member))
                            score += v.peelHeal;
                    }
                });
    return score;
}

Unit* ControlTrial::Beater(PlayerbotAI* botAI, Variant const& v)
{
    Player* const bot = botAI->GetBot();
    if (v.selfHp <= 0.0f || bot->GetHealthPct() > v.selfHp)
        return nullptr;

    Unit* best = nullptr;
    float nearest = 0.0f;
    for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("fight enemies")->Get())
    {
        Unit* const unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsPlayer() || !unit->IsAlive() || !Attacks(unit, bot) ||
            (v.selfAny <= 0.0f && !bot->IsWithinMeleeRange(unit)))
            continue;

        float const distance = bot->GetDistance(unit);
        if (!best || distance < nearest)
        {
            best = unit;
            nearest = distance;
        }
    }
    return best;
}

void ControlTrial::Note(Player* bot, Why why)
{
    static char const* const path = std::getenv("LAB_CONTROL_WHY");
    if (!path)
        return;
    static char const* const names[] = {"none",     "busy",  "far",       "taken",     "nofit",      "floor",  "immune",
                                        "held",     "waits", "healing",   "norow",     "chain",      "sight",  "picked",
                                        "refused",  "able",  "skillveto", "otherveto", "gcd",        "moving", "power",
                                        "cooldown", "range", "sees",      "target",    "impossible", "failed", "cast"};
    static std::array<std::array<std::atomic<uint32>, static_cast<std::size_t>(Why::Max)>, 24> counts{};
    static std::atomic<uint32> writtenMs{0};
    ++counts[bot->getClass() + (PlayerbotAI::IsHeal(bot) ? 12 : 0)][static_cast<std::size_t>(why)];
    uint32 last = writtenMs;
    uint32 const nowMs = getMSTime();
    if (nowMs - last < 20000 || !writtenMs.compare_exchange_strong(last, nowMs))
        return;
    std::ofstream file(path);
    for (std::size_t c = 0; c < counts.size(); ++c)
    {
        file << c;
        for (std::size_t w = 0; w < counts[c].size(); ++w)
            file << ' ' << names[w] << '=' << counts[c][w];
        file << '\n';
    }
}

bool ControlTrial::HealsFirst(PlayerbotAI* botAI)
{
    float const line = Of(botAI).dheal;
    Player* const bot = botAI->GetBot();
    if (line <= 0.0f || !PlayerbotAI::IsHeal(bot))
        return false;

    bool low = false;
    ForEachMate(bot, [&](Player* member) { low = low || member->GetHealthPct() <= line; });
    return low;
}

bool ControlTrial::KillRow(Variant const& v, uint8 row, Unit* target)
{
    CcOption const& option = CC_OPTIONS[row];
    if (option.Kind == CcKind::Silence)
        return v.silKill > (option.PlayerClass == CLASS_DEATH_KNIGHT ? 0.0f : 1.0f) && target->ToPlayer() &&
               PlayerbotAI::IsHeal(target->ToPlayer());
    return option.Kind == CcKind::Stun || option.Kind == CcKind::Horror;
}

bool ControlTrial::MateTargets(Player* bot, Unit* unit)
{
    bool targeted = false;
    ForEachMate(
        bot, [&](Player* member) { targeted = targeted || (member != bot && member->GetTarget() == unit->GetGUID()); });
    return targeted;
}

bool ControlTrial::RowOff(PlayerbotAI* botAI, std::string const& action)
{
    static std::set<std::string> const Added = {"silencing shot on enemy healer", "spell lock on enemy healer",
                                                "mind freeze on enemy healer", "strangulate",
                                                "strangulate on enemy healer"};
    if (action.starts_with("pummel swap"))
        return Of(botAI).arms <= 0.0f;
    return Added.contains(action) && Tune::Value(botAI, Tune::Key::IcRows, Of(botAI).irows) <= 0.0f;
}

bool ControlTrial::HealerInRange(PlayerbotAI* botAI, float range)
{
    Player* const bot = botAI->GetBot();
    for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("fight enemies")->Get())
    {
        Unit* const unit = botAI->GetUnit(guid);
        Player* const enemy = unit ? unit->ToPlayer() : nullptr;
        if (enemy && enemy->IsAlive() && PlayerbotAI::IsHeal(enemy) && bot->IsWithinCombatRange(enemy, range))
            return true;
    }
    return false;
}
