/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PvpValues.h"

#include <algorithm>

#include "BattleGroundTactics.h"
#include "BattlegroundEY.h"
#include "BattlegroundMgr.h"
#include "BattlegroundWS.h"
#include "GameObject.h"
#include "ObjectAccessor.h"
#include "Playerbots.h"
#include "PositionValue.h"
#include "RandomPlayerbotMgr.h"
#include "ReachRule.h"
#include "ServerFacade.h"
#include "SidePlan.h"
#include "Steering.h"

bool IsUnavailableCombatTarget(Player const* player, Unit const* target)
{
    return !player || !target || !target->IsInWorld() || target->GetMap() != player->GetMap() || !target->IsAlive() ||
           target->HasSpiritOfRedemptionAura() ||
           (target->IsPlayer() && target->ToPlayer()->HasPlayerFlag(PLAYER_FLAGS_GHOST));
}

bool IsHiddenEnemyPlayer(Player const* player, Unit const* unit)
{
    if (!player || !unit || !unit->IsControlledByPlayer() || !unit->IsInWorld() || unit->GetMap() != player->GetMap())
        return false;
    return ReachRule::Hidden(true, player->IsFriendlyTo(unit), player->CanSeeOrDetect(unit));
}

bool IsValidWsgCarrier(Player const* player, Unit const* carrier, bool friendly)
{
    Battleground const* bg = player ? player->GetBattleground() : nullptr;
    if (!bg || bg->GetBgTypeID(true) != BATTLEGROUND_WS || bg->GetStatus() != STATUS_IN_PROGRESS || !carrier ||
        !carrier->IsPlayer() || IsUnavailableCombatTarget(player, carrier))
        return false;
    TeamId flagTeam = friendly ? bg->GetOtherTeamId(player->GetTeamId()) : player->GetTeamId();
    BattlegroundWS const* warsong = static_cast<BattlegroundWS const*>(bg);
    return (carrier->ToPlayer()->GetTeamId() == player->GetTeamId()) == friendly &&
           warsong->GetFlagState(flagTeam) == BG_WS_FLAG_STATE_ON_PLAYER &&
           warsong->GetFlagPickerGUID(flagTeam) == carrier->GetGUID();
}

std::optional<BgSide::TaskKey> WsgTaskOf(PlayerbotAI* botAI)
{
    Player const* const bot = botAI->GetBot();
    Battleground const* const bg = bot->GetBattleground();
    if (!bg || bg->GetBgTypeID(true) != BATTLEGROUND_WS || bg->GetStatus() != STATUS_IN_PROGRESS || !bot->IsAlive())
        return std::nullopt;

    std::optional<BgSide::Task> const& task =
        botAI->GetAiObjectContext()->GetValue<std::optional<BgSide::Task>>("side task")->RefGet();
    return task ? std::optional(task->Key) : std::nullopt;
}

namespace
{
bool EscortsCarrier(BgSide::TaskKey const& task) { return task.Kind == BgSide::TaskKind::Escort && task.AboutFlag; }

bool GuardsFlag(BgSide::TaskKey const& task)
{
    return task.Kind == BgSide::TaskKind::Guard || task.Kind == BgSide::TaskKind::Relieve;
}
}  // namespace

bool IsWsgEscort(PlayerbotAI* botAI)
{
    std::optional<BgSide::TaskKey> const task = WsgTaskOf(botAI);
    return task && EscortsCarrier(*task);
}

uint32 WsgRank(Player const* bot)
{
    auto const& players = bot->GetBattleground()->GetPlayers();
    return std::ranges::count_if(
        players, [&](auto const& entry)
        { return entry.second->GetBgTeamId() == bot->GetBgTeamId() && entry.first < bot->GetGUID(); });
}

uint32 WsgEscortRank(Player const* bot)
{
    std::shared_ptr<SidePlan> const plan = SidePlans::Of(bot);
    if (!plan)
        return 0;

    auto const& players = bot->GetBattleground()->GetPlayers();
    return std::ranges::count_if(
        players,
        [&](auto const& entry)
        {
            auto const& [guid, player] = entry;
            if (player->GetBgTeamId() != bot->GetBgTeamId() || !(guid < bot->GetGUID()) || !player->IsAlive())
                return false;

            std::optional<BgSide::Task> const task = plan->TaskOf(player);
            return task && EscortsCarrier(task->Key);
        });
}

bool CanRespondToWsgCarrier(PlayerbotAI* botAI, Unit* carrier)
{
    Player* bot = botAI->GetBot();
    if (!IsValidWsgCarrier(bot, carrier, false) || !bot->CanSeeOrDetect(carrier) ||
        !ServerFacade::instance().IsDistanceLessOrEqualThan(ServerFacade::instance().GetDistance2d(bot, carrier),
                                                            VISIBILITY_DISTANCE_NORMAL) ||
        BGTactics::ShouldYieldWsgTactics(botAI))
        return false;
    std::optional<BgSide::TaskKey> const task = WsgTaskOf(botAI);
    Battleground* bg = bot->GetBattleground();
    return task && task->Kind == BgSide::TaskKind::Recover &&
           static_cast<BattlegroundWS*>(bg)->GetFlagPickerGUID(bg->GetOtherTeamId(bot->GetTeamId())) != bot->GetGUID();
}

bool IsWsgEscortTargetAllowed(PlayerbotAI* botAI, Unit const* target)
{
    Player* bot = botAI->GetBot();
    Battleground* bg = bot->GetBattleground();
    if (!bg || bg->GetBgTypeID(true) != BATTLEGROUND_WS)
        return true;
    if (!IsWsgEscort(botAI))
        return true;
    Unit* carrier = botAI->GetAiObjectContext()->GetValue<Unit*>("team flag carrier")->Get();
    if (carrier == bot || !IsValidWsgCarrier(bot, carrier, true))
        return true;
    if (IsUnavailableCombatTarget(bot, target))
        return false;
    constexpr float carrierThreatRadius = 45.0f;
    constexpr float selfDefenseRadius = 15.0f;
    // Its own fight holds an escort up while the carrier runs on into the next enemies
    constexpr float besideCarrier = 25.0f;
    std::optional<BgSide::Task> const task =
        botAI->GetAiObjectContext()->GetValue<std::optional<BgSide::Task>>("side task")->Get();
    // One that is held where it stands answers who is on it
    bool const isHeld = bot->HasAuraType(SPELL_AURA_MOD_DECREASE_SPEED) || bot->HasAuraType(SPELL_AURA_MOD_ROOT);
    if (task && task->Sticks && !bot->IsWithinDistInMap(carrier, besideCarrier) &&
        !(isHeld && bot->IsWithinMeleeRange(target)))
        return target->GetVictim() == carrier || target->IsWithinDistInMap(carrier, besideCarrier);
    return target->IsWithinDistInMap(carrier, carrierThreatRadius) || target->GetVictim() == carrier ||
           bot->IsWithinMeleeRange(target) ||
           (target->GetVictim() == bot && bot->IsWithinDistInMap(target, selfDefenseRadius));
}

bool ShouldRegroupWsgEscort(PlayerbotAI* botAI)
{
    Player* bot = botAI->GetBot();
    Battleground* bg = bot->GetBattleground();
    if (!bg || bg->GetBgTypeID(true) != BATTLEGROUND_WS || bg->GetStatus() != STATUS_IN_PROGRESS || !bot->IsAlive() ||
        !bot->IsInCombat() || !IsWsgEscort(botAI) || BGTactics::ShouldYieldWsgTactics(botAI))
        return false;
    AiObjectContext* context = botAI->GetAiObjectContext();
    Unit* carrier = context->GetValue<Unit*>("team flag carrier")->Get();
    Unit* enemy = context->GetValue<Unit*>("current target")->Get();
    constexpr float regroupDistance = 30.0f;
    return carrier != bot && IsValidWsgCarrier(bot, carrier, true) && enemy && !IsUnavailableCombatTarget(bot, enemy) &&
           !bot->IsWithinDistInMap(carrier, regroupDistance) && !IsWsgEscortTargetAllowed(botAI, enemy);
}

bool IsWsgSupportTarget(PlayerbotAI* botAI, Unit const* target)
{
    Player* bot = botAI->GetBot();
    Battleground* bg = bot->GetBattleground();
    if (!bg || bg->GetBgTypeID(true) != BATTLEGROUND_WS || bg->GetStatus() != STATUS_IN_PROGRESS || !target ||
        !target->IsPlayer() || IsUnavailableCombatTarget(bot, target))
        return false;
    std::optional<BgSide::TaskKey> const task = WsgTaskOf(botAI);
    if (!task)
        return false;
    Unit* carrier = botAI->GetAiObjectContext()->GetValue<Unit*>("team flag carrier")->Get();
    constexpr float carrierThreatRadius = 30.0f;
    constexpr float baseThreatRadius = 45.0f;
    bool nearObjective = false;
    if (EscortsCarrier(*task) && carrier != bot && IsValidWsgCarrier(bot, carrier, true))
        nearObjective = target->GetVictim() == carrier || target->IsWithinDistInMap(carrier, carrierThreatRadius);
    else if (GuardsFlag(*task))
    {
        GameObject* base =
            bg->GetBGObject(bot->GetTeamId() == TEAM_ALLIANCE ? BG_WS_OBJECT_A_FLAG : BG_WS_OBJECT_H_FLAG);
        nearObjective = base && target->IsWithinDistInMap(base, baseThreatRadius);
    }
    return nearObjective && bot->CanSeeOrDetect(target) && bot->IsValidAttackTarget(target) &&
           Steering::SeesToAct(bot, target);
}

ObjectGuid WsgSupportTargetValue::Calculate()
{
    Battleground* bg = bot->GetBattleground();
    if (!bg || bg->GetBgTypeID(true) != BATTLEGROUND_WS || bg->GetStatus() != STATUS_IN_PROGRESS || !bot->IsAlive())
        return ObjectGuid::Empty;
    if (static_cast<BattlegroundWS*>(bg)->GetFlagPickerGUID(bg->GetOtherTeamId(bot->GetTeamId())) == bot->GetGUID())
        return ObjectGuid::Empty;
    std::optional<BgSide::TaskKey> const task = WsgTaskOf(botAI);
    if (!task || (!GuardsFlag(*task) && !EscortsCarrier(*task)))
        return ObjectGuid::Empty;
    ObjectGuid result;
    float bestDistance = sPlayerbotAIConfig.SightDistance;
    for (ObjectGuid const& guid : AI_VALUE(GuidVector, "nearest enemy players"))
    {
        Player* enemy = ObjectAccessor::GetPlayer(bot->GetMap(), guid);
        if (!IsWsgSupportTarget(botAI, enemy))
            continue;
        float distance = bot->GetDistance(enemy);
        if (distance < bestDistance)
        {
            bestDistance = distance;
            result = guid;
        }
    }
    return result;
}

namespace
{
// a game from the random queue records BATTLEGROUND_RB as the player's type: use the rolled map
BattlegroundTypeId RealBgType(Player* bot)
{
    BattlegroundTypeId bgType = bot->GetBattlegroundTypeId();
    if (bgType == BATTLEGROUND_RB && bot->GetBattleground())
        bgType = bot->GetBattleground()->GetBgTypeID(true);
    return bgType;
}
}  // namespace

Unit* FlagCarrierValue::Calculate()
{
    Unit* carrier = nullptr;

    if (botAI->GetBot()->InBattleground())
    {
        Battleground* battleground = bot->GetBattleground();
        if (battleground && battleground->GetBgTypeID(true) == BATTLEGROUND_WS)
        {
            BattlegroundWS* warsong = static_cast<BattlegroundWS*>(battleground);
            TeamId flagTeam = sameTeam ? battleground->GetOtherTeamId(bot->GetTeamId()) : bot->GetTeamId();
            ObjectGuid guid = warsong->GetFlagPickerGUID(flagTeam);
            carrier = guid.IsEmpty() ? nullptr : ObjectAccessor::GetPlayer(bot->GetMap(), guid);
            return IsValidWsgCarrier(bot, carrier, sameTeam) &&
                           (ignoreRange || bot->IsWithinDistInMap(carrier, sPlayerbotAIConfig.SightDistance))
                       ? carrier
                       : nullptr;
        }

        if (RealBgType(botAI->GetBot()) == BATTLEGROUND_EY)
        {
            BattlegroundEY* bg = (BattlegroundEY*)botAI->GetBot()->GetBattleground();

            if (!bg)
                return nullptr;

            if (bg->GetFlagPickerGUID().IsEmpty())
                return nullptr;

            Player* fc = ObjectAccessor::GetPlayer(bg->GetBgMap(), bg->GetFlagPickerGUID());
            if (!fc)
                return nullptr;

            if (!sameTeam && (fc->GetTeamId() != bot->GetTeamId()))
                carrier = fc;

            if (sameTeam && (fc->GetTeamId() == bot->GetTeamId()))
                carrier = fc;

            if (carrier)
            {
                if (ignoreRange || bot->IsWithinDistInMap(carrier, sPlayerbotAIConfig.SightDistance))
                {
                    return carrier;
                }
                else
                    return nullptr;
            }
        }
    }

    return carrier;
}

std::vector<CreatureData const*> BgMastersValue::Calculate()
{
    BattlegroundTypeId bgTypeId = (BattlegroundTypeId)stoi(qualifier);

    std::vector<uint32> entries;
    std::map<TeamId, std::map<BattlegroundTypeId, std::vector<uint32>>> battleMastersCache =
        sRandomPlayerbotMgr.getBattleMastersCache();
    entries.insert(entries.end(), battleMastersCache[TEAM_NEUTRAL][bgTypeId].begin(),
                   battleMastersCache[TEAM_NEUTRAL][bgTypeId].end());
    entries.insert(entries.end(), battleMastersCache[TEAM_ALLIANCE][bgTypeId].begin(),
                   battleMastersCache[TEAM_ALLIANCE][bgTypeId].end());
    entries.insert(entries.end(), battleMastersCache[TEAM_HORDE][bgTypeId].begin(),
                   battleMastersCache[TEAM_HORDE][bgTypeId].end());

    std::vector<CreatureData const*> bmGuids;

    for (auto entry : entries)
    {
        for (auto creaturePair : WorldPosition().getCreaturesNear(0, entry))
        {
            bmGuids.push_back(creaturePair);
        }
    }

    return bmGuids;
}

CreatureData const* BgMasterValue::Calculate()
{
    CreatureData const* bmPair = NearestBm(false);
    if (!bmPair)
        bmPair = NearestBm(true);

    return bmPair;
}

CreatureData const* BgMasterValue::NearestBm(bool allowDead)
{
    WorldPosition botPos(bot);

    std::vector<CreatureData const*> bmPairs = AI_VALUE2(std::vector<CreatureData const*>, "bg masters", qualifier);

    float rDist = 0.0f;
    CreatureData const* rbmPair = nullptr;

    for (auto& bmPair : bmPairs)
    {
        if (!bmPair)
            continue;

        WorldPosition bmPos(bmPair->mapid, bmPair->posX, bmPair->posY, bmPair->posZ, bmPair->orientation);

        float dist = botPos.distance(bmPos);  // This is the aproximate travel distance.

        // Did we already find a closer unit that is not dead?
        if (rbmPair && rDist <= dist)
            continue;

        CreatureTemplate const* bmTemplate = sObjectMgr->GetCreatureTemplate(bmPair->id);
        if (!bmTemplate)
            continue;

        FactionTemplateEntry const* bmFactionEntry = sFactionTemplateStore.LookupEntry(bmTemplate->faction);

        // Is the unit hostile?
        if (Unit::GetFactionReactionTo(bot->GetFactionTemplateEntry(), bmFactionEntry) < REP_NEUTRAL)
            continue;

        AreaTableEntry const* area = bmPos.getArea();

        if (!area)
            continue;

        // Is the area hostile?
        if (area->team == 4 && bot->GetTeamId() == TEAM_ALLIANCE)
            continue;
        if (area->team == 2 && bot->GetTeamId() == TEAM_HORDE)
            continue;

        if (!allowDead)
        {
            Unit* unit = botAI->GetUnit(bmPair);

            if (!unit)
                continue;

            // Is the unit dead?
            if (unit->getDeathState() == DeathState::Dead)
                continue;
        }

        rbmPair = bmPair;
        rDist = dist;
    }

    return rbmPair;
}

BattlegroundTypeId RpgBgTypeValue::Calculate()
{
    GuidPosition guidPosition = AI_VALUE(GuidPosition, "rpg target");

    if (guidPosition)
        for (uint32 i = 1; i < MAX_BATTLEGROUND_QUEUE_TYPES; i++)
        {
            BattlegroundQueueTypeId queueTypeId = (BattlegroundQueueTypeId)i;

            BattlegroundTypeId bgTypeId = sBattlegroundMgr->BGTemplateId(queueTypeId);

            Battleground* bg = sBattlegroundMgr->GetBattlegroundTemplate(bgTypeId);
            if (!bg)
                continue;

            if (bot->GetLevel() < bg->GetMinLevel())
                continue;

            // check if already in queue
            if (bot->InBattlegroundQueueForBattlegroundQueueType(queueTypeId))
                continue;

            std::map<TeamId, std::map<BattlegroundTypeId, std::vector<uint32>>> battleMastersCache =
                sRandomPlayerbotMgr.getBattleMastersCache();

            for (auto& entry : battleMastersCache[TEAM_NEUTRAL][bgTypeId])
                if (entry == guidPosition.GetEntry())
                    return bgTypeId;

            for (auto& entry : battleMastersCache[bot->GetTeamId()][bgTypeId])
                if (entry == guidPosition.GetEntry())
                    return bgTypeId;
        }

    return BATTLEGROUND_TYPE_NONE;
}
