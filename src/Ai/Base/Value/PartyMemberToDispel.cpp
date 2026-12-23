/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PartyMemberToDispel.h"

#include <optional>

#include "BotTactics.h"
#include "DispelFacts.h"
#include "Group.h"
#include "GroupClaimsBot.h"
#include "NaturalReaction.h"
#include "Pet.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "ReactionKeys.h"
#include "SpellMgr.h"

namespace
{
// Dispel Magic reaches 40 yd on a friendly unit but only 30 yd on a hostile (charmed) one
struct Range
{
    float friendly;
    float hostile;
};

// Asked again this soon it is the same check: the trigger, its row and the action read one pick
constexpr uint32 SAME_CHECK_MS = 10;

DispelRules::Role RoleOf(Player* player)
{
    if (PlayerbotAI::IsHeal(player))
        return DispelRules::Role::Healer;
    return PlayerbotAI::IsTank(player) ? DispelRules::Role::Tank : DispelRules::Role::Other;
}
}  // namespace

Unit* PartyMemberToDispel::Get()
{
    // A cached value older than the cadence's interval is computed again, and one of an earlier update once the answer
    // to an aura is due or a friend has a new one
    uint32 const now = getMSTime();
    uint32 const ageMs = now - lastCheckTime;
    bool const cadence = botAI->GetTactics().IsNaturalCadenceActive();
    uint32 const cadenceMs = ReactionCheckIntervalMs(checkInterval, true, sPlayerbotAIConfig.NaturalCadence.CheckMs);
    if (lastCheckTime &&
        ((cadence && ageMs >= cadenceMs) || (ageMs >= SAME_CHECK_MS && ReactionKeys::LookAtAuras(botAI, now))))
        lastCheckTime = 0;

    return PartyMemberValue::Get();
}

uint64 PartyMemberToDispel::ReadyFrees() const
{
    uint64 frees = 0;
    for (FreeTool const& tool : freeTools)
    {
        uint32 const id = tool.spellId ? tool.spellId->Get() : 0;
        if (id && bot->HasSpell(id) && !bot->GetSpellHistory()->HasCooldown(id))
            frees |= tool.frees;
    }
    return frees;
}

// One pass over the bot's group (its own subgroup first, then group order; without a group the bot and its pet), no
// allocation. The tier walk first, the claim and line of sight only for a unit that would become the pick. With a
// spell the bot knows, a unit is within that spell's range, tested the way the core tests the cast
Unit* PartyMemberToDispel::Calculate()
{
    pickRank = DispelRules::Rank{};
    uint32 const dispelType = atoi(qualifier.c_str());

    std::optional<Range> range;
    std::size_t const spellStart = qualifier.find(' ');
    if (spellStart != std::string::npos)
    {
        uint32 const spellId = AI_VALUE2(uint32, "spell id", qualifier.substr(spellStart + 1));
        if (SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId))
            range = Range{spellInfo->GetMaxRange(true, bot), spellInfo->GetMaxRange(false, bot)};
    }

    uint32 const now = getMSTime();
    uint32 const dispelMask = dispelType < 32 ? 1u << dispelType : 0;
    // From now on the bot is told when a friend gets such an aura (BotEvents::AllyAura)
    if (range)
        botAI->GetBotSkill().Reactions().NoteDispels(dispelMask);

    bool const anyDue = ReactionKeys::AuraDue(botAI, now);
    uint64 const readyFrees = ReadyFrees();
    Player* const master = GetMaster();
    float const reach = sPlayerbotAIConfig.SpellDistance * 2;
    Unit* best = nullptr;

    auto const consider = [&](Unit* unit, DispelRules::Role role, bool isMaster, uint32 walk)
    {
        if (!unit || !unit->IsAlive() || !unit->IsInWorld() || unit->GetMapId() != bot->GetMapId())
            return;
        if (Player* const player = unit->ToPlayer())
            if (player->IsGameMaster())
                return;
        if (bot->GetDistance(unit) >= reach)
            return;
        if (range && !bot->IsWithinCombatRange(unit, bot->IsHostileTo(unit) ? range->hostile : range->friendly))
            return;

        DispelRules::Rank const rank{DispelFacts::WorstTier(botAI, unit, dispelType, unit == bot ? readyFrees : 0),
                                     role, isMaster, walk,
                                     anyDue && ReactionKeys::DueDispel(botAI, unit, dispelMask, now)};
        if (!DispelRules::Before(rank, pickRank) || GroupClaims::SeenDispel(botAI, unit, dispelType) ||
            !CastSees(bot, unit))
            return;
        best = unit;
        pickRank = rank;
    };
    auto const member = [&](Player* player, uint32 walk)
    {
        consider(player, RoleOf(player), player == master, walk);
        if (Pet* const pet = player->GetPet())
            consider(pet, DispelRules::Role::Pet, false, walk);
    };

    Group* const group = bot->GetGroup();
    if (!group)
    {
        member(bot, 0);
        return best;
    }

    uint32 walk = 0;
    for (bool const ownSubGroup : {true, false})
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* const player = ref->GetSource();
            if (!player || (ref->getSubGroup() == bot->GetSubGroup()) != ownSubGroup ||
                !ReachRule::InReach(bot, player))
                continue;
            member(player, walk++);
            if (DispelRules::Unbeatable(pickRank) && (!anyDue || pickRank.due))
                return best;
        }
    return best;
}
