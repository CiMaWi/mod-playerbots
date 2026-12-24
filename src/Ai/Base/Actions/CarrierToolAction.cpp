/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "CarrierToolAction.h"

#include <array>
#include <string_view>

#include "CastSource.h"
#include "Playerbots.h"
#include "PvpTriggers.h"
#include "SideTypes.h"
#include "SurvivalPick.h"

namespace
{
enum class When : uint8
{
    Running,  // with a long way to go
    Hunted,   // an enemy is near
    Snared,   // slowed or rooted
    Closed,   // an enemy is within reach of an area around the carrier
    Chased    // the same, on the run
};

struct Tool
{
    uint8 Class;
    char const* Spell;
    When Use;
    float BelowHealth;  // in percent
};

constexpr float ANY_HEALTH = 101.0f;
constexpr float NEAR_YARDS = 30.0f;
constexpr float REACH_YARDS = 9.0f;
constexpr float LONG_WAY = 40.0f;

// In order of use within a class
constexpr std::array TOOLS = {Tool{CLASS_WARRIOR, "last stand", When::Hunted, 35.0f},
                              Tool{CLASS_WARRIOR, "enraged regeneration", When::Hunted, 60.0f},
                              Tool{CLASS_WARRIOR, "shield wall", When::Hunted, 60.0f},
                              Tool{CLASS_PALADIN, "lay on hands", When::Hunted, 25.0f},
                              Tool{CLASS_PALADIN, "hand of freedom", When::Snared, ANY_HEALTH},
                              Tool{CLASS_PALADIN, "divine protection", When::Hunted, 60.0f},
                              Tool{CLASS_PALADIN, "sacred shield", When::Hunted, ANY_HEALTH},
                              Tool{CLASS_HUNTER, "master's call", When::Snared, ANY_HEALTH},
                              Tool{CLASS_HUNTER, "deterrence", When::Hunted, 50.0f},
                              Tool{CLASS_ROGUE, "sprint", When::Hunted, ANY_HEALTH},
                              Tool{CLASS_ROGUE, "evasion", When::Closed, 75.0f},
                              Tool{CLASS_ROGUE, "cloak of shadows", When::Snared, ANY_HEALTH},
                              Tool{CLASS_PRIEST, "desperate prayer", When::Hunted, 45.0f},
                              Tool{CLASS_PRIEST, "pain suppression", When::Hunted, 50.0f},
                              Tool{CLASS_PRIEST, "power word: shield", When::Hunted, ANY_HEALTH},
                              Tool{CLASS_PRIEST, "psychic scream", When::Closed, 80.0f},
                              Tool{CLASS_PRIEST, "renew", When::Hunted, 90.0f},
                              Tool{CLASS_DEATH_KNIGHT, "vampiric blood", When::Hunted, 50.0f},
                              Tool{CLASS_DEATH_KNIGHT, "icebound fortitude", When::Hunted, 60.0f},
                              Tool{CLASS_DEATH_KNIGHT, "anti-magic shell", When::Hunted, 80.0f},
                              Tool{CLASS_DEATH_KNIGHT, "rune tap", When::Hunted, 60.0f},
                              Tool{CLASS_SHAMAN, "shamanistic rage", When::Hunted, 60.0f},
                              Tool{CLASS_SHAMAN, "riptide", When::Hunted, 80.0f},
                              Tool{CLASS_SHAMAN, "earthbind totem", When::Closed, ANY_HEALTH},
                              Tool{CLASS_MAGE, "ice barrier", When::Hunted, ANY_HEALTH},
                              Tool{CLASS_MAGE, "blink", When::Chased, ANY_HEALTH},
                              Tool{CLASS_MAGE, "frost nova", When::Closed, ANY_HEALTH},
                              Tool{CLASS_MAGE, "mana shield", When::Hunted, 70.0f},
                              Tool{CLASS_WARLOCK, "shadow ward", When::Hunted, 80.0f},
                              Tool{CLASS_DRUID, "barkskin", When::Hunted, 70.0f},
                              Tool{CLASS_DRUID, "travel form", When::Running, ANY_HEALTH}};

bool EnemyWithin(Player* bot, GuidVector const& enemies, float yards)
{
    return std::any_of(enemies.begin(), enemies.end(),
                       [&](ObjectGuid const& guid)
                       {
                           Player const* const enemy = ObjectAccessor::GetPlayer(*bot, guid);
                           return enemy && enemy->IsAlive() && bot->IsWithinDist(enemy, yards);
                       });
}
}  // namespace

char const* CarrierToolAction::FindTool(bool isFar)
{
    GuidVector const enemies = AI_VALUE(GuidVector, "nearest enemy players");
    bool const hunted = EnemyWithin(bot, enemies, NEAR_YARDS);
    bool const closed = hunted && EnemyWithin(bot, enemies, REACH_YARDS);
    bool const snared = bot->HasAuraType(SPELL_AURA_MOD_DECREASE_SPEED) || bot->HasAuraType(SPELL_AURA_MOD_ROOT);
    bool const moves = bot->isMoving();
    // A cat that dashes is faster as it is
    bool const runs = moves && isFar && !botAI->HasAura("dash", bot);
    CastSourceScope const castSource(botAI, ESCAPE_PRESS_SOURCE);  // every tool saves the carrier or gets it on
    for (auto const& [ofClass, spell, use, belowHealth] : TOOLS)
    {
        bool const fits = (use == When::Running && runs) || (use == When::Chased && closed && moves) ||
                          (use == When::Hunted && hunted) || (use == When::Closed && closed) ||
                          (use == When::Snared && snared);
        if (ofClass == bot->getClass() && fits && bot->GetHealthPct() < belowHealth && !botAI->HasAura(spell, bot) &&
            botAI->CanCastSpell(spell, bot) &&
            !(std::string_view(spell) == "mana shield" && Survival::KeepsManaForIceBlock(bot)))
            return spell;
    }
    return nullptr;
}

bool CarrierToolAction::isUseful()
{
    _tool = nullptr;
    if (!PlayerHasFlag::Carries(bot) || bot->IsNonMeleeSpellCast(false, false, true))
        return false;
    std::optional<BgSide::Task> const task = AI_VALUE(std::optional<BgSide::Task>, "side task");
    if (task && task->Tools)
        _tool = FindTool(bot->GetExactDist2d(task->At.X, task->At.Y) > LONG_WAY);
    return _tool;
}

bool CarrierToolAction::Execute(Event /*event*/)
{
    CastSourceScope const castSource(botAI, ESCAPE_PRESS_SOURCE);
    return _tool && botAI->CastSpell(_tool, bot);
}
