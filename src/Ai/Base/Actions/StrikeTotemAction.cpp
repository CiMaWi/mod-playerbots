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
#include "TotemRules.h"

namespace
{
using TotemRules::Sides;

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
    // Whom these totems serve, by the class a player sees
    for (ObjectGuid const guid : attackers)
    {
        Unit* const unit = guid.IsPlayer() ? botAI->GetUnit(guid) : nullptr;
        if (!unit)
            continue;
        uint8 const type = unit->getClass();
        bool const both = type == CLASS_DRUID || type == CLASS_SHAMAN;
        sides.enemyMelee = sides.enemyMelee || both || type == CLASS_WARRIOR || type == CLASS_PALADIN ||
                           type == CLASS_ROGUE || type == CLASS_DEATH_KNIGHT;
        sides.enemyCaster =
            sides.enemyCaster || both || type == CLASS_MAGE || type == CLASS_WARLOCK || type == CLASS_PRIEST;
    }
    return sides;
}

// Instant spells whose damage kills a totem, the cheapest first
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
    Unit* const target = AI_VALUE(Unit*, "current target");
    if (!bot->IsInCombat() || PlayerbotAI::IsHeal(bot) || !(bot->InBattleground() || (target && target->IsPlayer())))
        return nullptr;

    bool const fights = target && target->IsAlive();
    if (!TotemRules::Spare(fights, fights && bot->IsWithinLOSInMap(target), fights ? bot->GetExactDist(target) : 0.0f,
                           PlayerbotAI::IsMelee(bot)))
        return nullptr;

    GuidVector const totems = AI_VALUE(GuidVector, "nearest totems");
    if (totems.empty())
        return nullptr;

    Sides const sides = SidesOf(botAI, bot, AI_VALUE(GuidVector, "attackers"));
    Unit* best = nullptr;
    TotemRules::Worth most = TotemRules::Worth::None;
    for (ObjectGuid const guid : totems)
    {
        Unit* const totem = botAI->GetUnit(guid);
        if (!totem || !totem->IsAlive() || totem->GetHealth() > TotemRules::ONE_HIT_HEALTH ||
            !totem->GetOwnerGUID().IsPlayer() || !bot->IsValidAttackTarget(totem))
            continue;
        TotemRules::Worth const worth =
            TotemRules::WorthOf(sSpellMgr->GetFirstSpellInChain(totem->GetUInt32Value(UNIT_CREATED_BY_SPELL)), sides,
                                bot->GetExactDist(totem));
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
    uint32 const id = totem && totem->IsAlive() ? StrikeFor(botAI, totem) : 0;
    return id && botAI->CastSpell(id, totem);
}
