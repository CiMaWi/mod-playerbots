/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "FightListValue.h"

#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include "Awareness.h"
#include "AwarenessRules.h"
#include "Chat.h"
#include "CombatManager.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "StringFormat.h"
#include "Tokenize.h"
#include "WorldPvp.h"

using namespace FightListRules;

namespace
{
UnitKind KindOf(Unit const* unit)
{
    if (unit->IsPlayer())
        return UnitKind::Player;
    return unit->IsControlledByPlayer() ? UnitKind::Pet : UnitKind::Creature;
}

void AddReferences(Player* player, std::vector<Unit*>& candidates)
{
    for (auto const& [guid, reference] : player->GetCombatManager().GetPvPCombatRefs())
        candidates.push_back(reference->GetOther(player));
}

std::string NameWord(std::string name)
{
    std::replace(name.begin(), name.end(), ' ', '_');
    return name;
}

// The list has more than "attackers" to say: an open-world fight with players, the bot's or a member's
bool InPlayerFight(Player* bot)
{
    return !bot->GetMap()->Instanceable() && (bot->GetCombatManager().HasPvPCombat() || bot->GetGroup());
}
}  // namespace

List FightListValue::Calculate()
{
    List list;
    if (!botAI->AllowActivity(ALL_ACTIVITY))
        return list;

    bool const openWorld = !bot->GetMap()->Instanceable();
    OurSide side;
    side.bot = bot->GetGUID().GetRawValue();
    side.pet = bot->GetPetGUID().GetRawValue();

    GuidVector const attackers = AI_VALUE(GuidVector, "attackers");
    Unit* const target = AI_VALUE(Unit*, "current target");
    Unit* const victim = bot->GetVictim();
    Player* const opponent = bot->duel ? bot->duel->Opponent : nullptr;

    std::vector<Unit*> candidates;
    for (ObjectGuid const guid : attackers)
        candidates.push_back(botAI->GetUnit(guid));
    for (Player* const member : ReachRule::MembersInReach(bot))
    {
        if (member != bot)
            side.mates.push_back(member->GetGUID().GetRawValue());
        if (openWorld)
            AddReferences(member, candidates);
    }
    if (openWorld)
    {
        candidates.insert(candidates.end(), {target, victim, opponent});
        // A caster in its first cast has no reference yet
        if (AwarenessRules::Picture const* const picture = Awareness::OpenWorldPicture(botAI))
            for (std::size_t i = 0; i < picture->count; ++i)
            {
                AwarenessRules::Seen const& seen = picture->units[i];
                if (seen.type == AwarenessRules::UnitType::Player && seen.side != AwarenessRules::Side::Ally)
                    candidates.push_back(ObjectAccessor::GetUnit(*bot, ObjectGuid(seen.guid)));
            }
    }
    std::sort(candidates.begin(), candidates.end());
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());

    for (Unit* const unit : candidates)
    {
        // A member's enemy may stand farther off than the bot sees
        if (!unit || unit == bot || !ReachRule::InReach(bot, unit) ||
            (openWorld && !bot->IsWithinDistInMap(unit, AwarenessRules::PICTURE_YARDS)))
            continue;
        Facts facts;
        facts.present = unit->GetMap() == bot->GetMap() && unit->IsAlive() && bot->IsValidAttackTarget(unit) &&
                        bot->CanSeeOrDetect(unit);
        if (openWorld && !facts.present)
            continue;
        facts.reference = bot->GetCombatManager().GetPvPCombatRefs().contains(unit->GetGUID());
        facts.fightsWhom = Awareness::FightsWhom(bot, unit);
        facts.ownTarget = unit == target || unit == victim;
        facts.duelOpponent = unit == opponent;
        facts.attacker = std::find(attackers.begin(), attackers.end(), unit->GetGUID()) != attackers.end();
        std::uint8_t const why = WhyOf(facts, side);
        if (Admits(facts, why, openWorld))
            list.push_back({unit->GetGUID().GetRawValue(), bot->GetExactDist(unit), KindOf(unit), why});
    }
    Order(list);
    return list;
}

GuidVector FightListValue::Fighters(PlayerbotAI* botAI)
{
    AiObjectContext* const context = botAI->GetAiObjectContext();
    GuidVector fighters = context->GetValue<GuidVector>("attackers")->Get();
    if (!InPlayerFight(botAI->GetBot()))
        return fighters;
    for (Entry const& entry : context->GetValue<List>("fight list")->RefGet())
    {
        if (!Fights(entry))
            continue;
        // the list may be older than "attackers", which names a duel opponent or a marked player
        ObjectGuid const guid(entry.guid);
        if (std::find(fighters.begin(), fighters.end(), guid) != fighters.end())
            continue;
        Unit* const unit = botAI->GetUnit(guid);
        if (unit && !WorldPvp::LeftAlone(botAI, unit))
            fighters.push_back(guid);
    }
    return fighters;
}

uint32 FightListValue::OnBotWithoutSwing(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    if (!InPlayerFight(bot))
        return 0;
    uint32 count = 0;
    // read for every table row: no copy of the list
    for (Entry const& entry : botAI->GetAiObjectContext()->GetValue<List>("fight list")->RefGet())
    {
        if (!(entry.why & WHY_ON_BOT))
            continue;
        Unit* const unit = botAI->GetUnit(ObjectGuid(entry.guid));
        // "on bot" covers the bot's pet too, which is no attacker of the bot
        if (unit && unit->IsAlive())
            count += CountsWithoutSwing(entry.kind, Awareness::FightsWhom(bot, unit) == bot->GetGUID().GetRawValue(),
                                        unit->GetVictim() == bot);
    }
    return count;
}

bool FightListValue::HandleCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest)
{
    constexpr std::string_view EXPECT = "expect=";
    Player* const bot = botAI->GetBot();
    std::map<std::string, std::uint8_t> wanted;
    bool const check = rest.starts_with(EXPECT);
    bool usage = !check && !rest.empty();
    if (check && rest.substr(EXPECT.size()) != "none")
        for (std::string_view const item : Acore::Tokenize(rest.substr(EXPECT.size()), ',', false))
        {
            std::size_t const colon = item.find(':');
            std::uint8_t const why = colon == std::string_view::npos ? 0 : WhyFrom(item.substr(colon + 1));
            usage = usage || !why;
            wanted[std::string(item.substr(0, colon))] = why;
        }
    if (usage || (check && rest.size() == EXPECT.size()))
    {
        handler->SendErrorMessage(
            "Usage: .playerbots fight list <bot> [expect=none|<name>:<ref+onbot+onmate+mine+threat>,..]");
        return false;
    }

    Value<List>* const value = botAI->GetAiObjectContext()->GetValue<List>("fight list");
    value->Reset();
    // A pet or summon of a named enemy may be in the list unnamed: which of them are out no test can say
    std::map<std::string, std::uint8_t> const named = wanted;
    auto const ofNamed = [&named](Unit* unit)
    {
        Player* const owner = unit && !unit->IsPlayer() ? unit->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
        return owner && named.contains(owner->GetName());
    };
    std::string text;
    std::string wrong;
    for (Entry const& entry : value->Get())
    {
        Unit* const unit = ObjectAccessor::GetUnit(*bot, ObjectGuid(entry.guid));
        std::string const name = unit ? NameWord(unit->GetName()) : "?";
        text += Acore::StringFormat(" {}:{}:{:.0f}yd", name, WhyText(entry.why), entry.yards);
        auto const want = wanted.find(name);
        if (want == wanted.end())
        {
            if (!ofNamed(unit))
                wrong += Acore::StringFormat(" extra {}", name);
            continue;
        }
        if ((entry.why & want->second) != want->second)
            wrong += Acore::StringFormat(" want {}:{}", name, WhyText(want->second));
        wanted.erase(want);
    }
    for (auto const& [name, why] : wanted)
        wrong += Acore::StringFormat(" missing {}:{}", name, WhyText(why));

    std::string line = Acore::StringFormat("fight list of {}:{}", bot->GetName(), text.empty() ? " none" : text);
    if (check)
        line = wrong.empty() ? Acore::StringFormat("FIXTURE check {}: ok, {}", bot->GetName(), line)
                             : Acore::StringFormat("FIXTURE check {}: gap,{}; {}", bot->GetName(), wrong, line);
    LOG_INFO("playerbots", "{}", line);
    handler->SendSysMessage(line);
    return true;
}
