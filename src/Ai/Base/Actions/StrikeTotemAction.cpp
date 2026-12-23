/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "StrikeTotemAction.h"

#include <span>

#include "Playerbots.h"
#include "ReachRule.h"
#include "SpellHistory.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "TargetTrial.h"

namespace
{
constexpr uint32 ONE_HIT_HEALTH = 200;

struct Sides
{
    bool ownFear = false;
    bool ownMelee = false;
    bool ownCaster = false;
    bool ownPoison = false;
    bool enemyMelee = false;
    bool enemyCaster = false;
};

Sides SidesOf(PlayerbotAI* botAI, Player* bot, GuidVector const& attackers)
{
    Sides sides;
    auto const own = [&sides](Player* member)
    {
        uint8 const type = member->getClass();
        sides.ownFear = sides.ownFear || type == CLASS_PRIEST || type == CLASS_WARLOCK || type == CLASS_WARRIOR;
        sides.ownPoison = sides.ownPoison || type == CLASS_ROGUE || type == CLASS_DEATH_KNIGHT || type == CLASS_HUNTER;
        if (PlayerbotAI::IsDps(member))
            (PlayerbotAI::IsMelee(member) ? sides.ownMelee : sides.ownCaster) = true;
    };
    own(bot);
    for (Player* member : ReachRule::MembersInReach(bot))
        if (member->IsAlive())
            own(member);
    for (ObjectGuid const guid : attackers)
        if (guid.IsPlayer())
            if (Unit* const unit = botAI->GetUnit(guid))
                if (Player* const enemy = unit->ToPlayer(); enemy && PlayerbotAI::IsDps(enemy))
                    (PlayerbotAI::IsMelee(enemy) ? sides.enemyMelee : sides.enemyCaster) = true;
    return sides;
}

// 3 much, 2 some, 1 little, 0 not worth a strike
uint32 Worth(Unit const* totem, Sides const& sides, Player const* bot)
{
    switch (sSpellMgr->GetFirstSpellInChain(totem->GetUInt32Value(UNIT_CREATED_BY_SPELL)))
    {
        case 16190:  // Mana Tide
            return 3;
        case 8177:  // Grounding
            return sides.ownCaster ? 3 : 0;
        case 8143:  // Tremor
            return sides.ownFear ? 3 : 0;
        case 30706:  // Wrath
            return 3;
        case 2484:  // Earthbind
            return sides.ownMelee ? 3 : 0;
        case 8170:  // Cleansing
            return sides.ownPoison ? 3 : 1;
        case 8512:  // Windfury
            return sides.enemyMelee ? 3 : 0;
        case 8075:  // Strength of Earth
            return sides.enemyMelee ? 2 : 0;
        case 3738:  // Wrath of Air
        case 8227:  // Flametongue
            return sides.enemyCaster ? 2 : 0;
        case 5394:  // Healing Stream
            return 2;
        case 8190:  // Magma
            return bot->GetExactDist(totem) < 8.0f ? 2 : 1;
        case 5675:  // Mana Spring
        case 3599:  // Searing
            return 1;
        default:
            return 0;
    }
}

std::span<char const* const> SpellsOf(uint8 type)
{
    static constexpr char const* WARRIOR[] = {"heroic throw", "victory rush", "shield slam", "bloodthirst",
                                              "mortal strike"};
    static constexpr char const* PALADIN[] = {"judgement of light", "judgement of wisdom", "judgement of justice",
                                              "crusader strike", "exorcism"};
    static constexpr char const* HUNTER[] = {"arcane shot", "mongoose bite"};
    static constexpr char const* ROGUE[] = {"hemorrhage", "sinister strike"};
    static constexpr char const* PRIEST[] = {"shadow word: death"};
    static constexpr char const* DEATH_KNIGHT[] = {"icy touch", "plague strike", "blood strike", "death coil"};
    static constexpr char const* SHAMAN[] = {"frost shock", "earth shock", "lava lash"};
    static constexpr char const* MAGE[] = {"ice lance", "fire blast", "arcane barrage"};
    static constexpr char const* WARLOCK[] = {"shadowburn"};
    static constexpr char const* DRUID[] = {"moonfire", "mangle (cat)", "claw", "mangle (bear)"};
    switch (type)
    {
        case CLASS_WARRIOR:
            return WARRIOR;
        case CLASS_PALADIN:
            return PALADIN;
        case CLASS_HUNTER:
            return HUNTER;
        case CLASS_ROGUE:
            return ROGUE;
        case CLASS_PRIEST:
            return PRIEST;
        case CLASS_DEATH_KNIGHT:
            return DEATH_KNIGHT;
        case CLASS_SHAMAN:
            return SHAMAN;
        case CLASS_MAGE:
            return MAGE;
        case CLASS_WARLOCK:
            return WARLOCK;
        case CLASS_DRUID:
            return DRUID;
        default:
            return {};
    }
}

bool InRange(Player* bot, Unit* totem, SpellInfo const* info)
{
    if (info->RangeEntry && (info->RangeEntry->Flags & SPELL_RANGE_MELEE))
        return bot->IsWithinMeleeRange(totem);
    float const range = info->GetMaxRange(false, bot);
    return bot->GetExactDist(totem) <= range + bot->GetCombatReach() + totem->GetCombatReach();
}

uint32 StrikeFor(PlayerbotAI* botAI, Unit* totem)
{
    for (char const* const name : SpellsOf(botAI->GetBot()->getClass()))
    {
        uint32 const id = botAI->GetAiObjectContext()->GetValue<uint32>("spell id", name)->Get();
        SpellInfo const* const info = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
        if (info && !info->CalcCastTime(botAI->GetBot()) &&
            !botAI->GetBot()->GetSpellHistory()->HasGlobalCooldown(info) &&
            info->CheckShapeshift(botAI->GetBot()->GetShapeshiftForm()) == SPELL_CAST_OK &&
            InRange(botAI->GetBot(), totem, info) && botAI->CanCastSpell(id, totem))
            return id;
    }
    return 0;
}
}  // namespace

Unit* TotemToStrikeValue::Calculate()
{
    TargetTrial::Variant const& v = TargetTrial::Of(botAI);
    if (v.totem <= 0.0f || !bot->InBattleground() || !bot->IsInCombat())
        return nullptr;
    if (PlayerbotAI::IsHeal(bot) && v.totemHeal <= 0.0f)
        return nullptr;

    // Only while the bot can do nothing to its own target
    if (v.totemFree > 0.0f)
    {
        Unit* const target = AI_VALUE(Unit*, "current target");
        float const range = PlayerbotAI::IsMelee(bot) ? 8.0f : 36.0f;
        if (target && target->IsAlive() && bot->GetExactDist(target) < range && bot->IsWithinLOSInMap(target))
            return nullptr;
    }

    GuidVector const totems = AI_VALUE(GuidVector, "nearest totems");
    if (totems.empty())
        return nullptr;

    Sides const sides = SidesOf(botAI, bot, AI_VALUE(GuidVector, "attackers"));
    Unit* best = nullptr;
    uint32 most = static_cast<uint32>(v.totem) - 1;
    for (ObjectGuid const guid : totems)
    {
        Unit* const totem = botAI->GetUnit(guid);
        if (!totem || !totem->IsAlive() || totem->GetHealth() > ONE_HIT_HEALTH || !bot->IsHostileTo(totem))
            continue;
        uint32 const worth = Worth(totem, sides, bot);
        // Never a turn for it: the fight goes on where the bot looks
        if (worth > most && bot->HasInArc(CAST_ANGLE_IN_FRONT, totem) && bot->IsWithinLOSInMap(totem) &&
            StrikeFor(botAI, totem))
        {
            best = totem;
            most = worth;
        }
    }
    return best;
}

bool TotemToStrikeTrigger::IsActive() { return AI_VALUE(Unit*, "totem to strike") != nullptr; }

bool StrikeTotemAction::Execute(Event /*event*/)
{
    Unit* const totem = AI_VALUE(Unit*, "totem to strike");
    if (!totem || !totem->IsAlive())
        return false;
    uint32 const id = StrikeFor(botAI, totem);
    bool const cast = id && botAI->CastSpell(id, totem);
    if (id)
        LOG_INFO("playerbots", "TRIAL totem {} class {} spell {} at {} entry {} {} {} {} {}", bot->GetName(),
                 bot->getClass(), id, totem->GetName(), totem->GetEntry(), cast ? "cast" : "refused",
                 botAI->LastPrepareResult(), bot->HasInArc(CAST_ANGLE_IN_FRONT, totem), bot->isMoving());
    return cast;
}
