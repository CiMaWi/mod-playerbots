/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PlaceHoldValue.h"

#include <cfloat>

#include "BattleGroundTactics.h"
#include "BattlegroundAB.h"
#include "BattlegroundAV.h"
#include "BattlegroundIC.h"
#include "GameObject.h"
#include "Playerbots.h"
#include "PvpValues.h"
#include "SideTypes.h"
#include "Spell.h"

namespace
{
FlagRules::PlaceNow Now(bool assaulted, bool ours)
{
    return ours ? FlagRules::PlaceNow::Ours : assaulted ? FlagRules::PlaceNow::Assaulted : FlagRules::PlaceNow::NotOurs;
}

FlagRules::PlaceNow StateOf(Battleground* bg, uint32 place, TeamId team)
{
    bool const alliance = team == TEAM_ALLIANCE;
    switch (bg->GetBgTypeID(true))
    {
        case BATTLEGROUND_AB:
        {
            uint8 const state = static_cast<BattlegroundAB*>(bg)->GetCapturePointInfo(place)._state;
            return Now(state == (alliance ? BG_AB_NODE_STATE_ALLY_CONTESTED : BG_AB_NODE_STATE_HORDE_CONTESTED),
                       state == (alliance ? BG_AB_NODE_STATE_ALLY_OCCUPIED : BG_AB_NODE_STATE_HORDE_OCCUPIED));
        }
        case BATTLEGROUND_AV:
        {
            BG_AV_NodeInfo const& node = static_cast<BattlegroundAV*>(bg)->GetAVNodeInfo(place);
            // A tower whose time has run is destroyed, a graveyard is ours
            return Now(node.OwnerId == team && node.State == POINT_ASSAULTED,
                       node.State == POINT_DESTROYED || (node.OwnerId == team && node.State == POINT_CONTROLLED));
        }
        case BATTLEGROUND_IC:
        {
            uint32 const state = static_cast<BattlegroundIC*>(bg)->GetICNodePoint(place).nodeState;
            return Now(state == (alliance ? NODE_STATE_CONFLICT_A : NODE_STATE_CONFLICT_H),
                       state == (alliance ? NODE_STATE_CONTROLLED_A : NODE_STATE_CONTROLLED_H));
        }
        default:
            return FlagRules::PlaceNow::NotOurs;
    }
}

// The place this flag belongs to and the time it takes to fall; no time on a map without such places
void Identify(Battleground* bg, GameObject const* flag, FlagRules::Hold& hold)
{
    float best = FLT_MAX;
    auto const consider = [&](uint32 place, float x, float y)
    {
        float const distance = flag->GetExactDist2dSq(x, y);
        if (distance >= best)
            return;
        best = distance;
        hold.Place = place;
    };

    switch (bg->GetBgTypeID(true))
    {
        case BATTLEGROUND_AB:
            for (uint32 place = 0; place < BG_AB_DYNAMIC_NODES_COUNT; ++place)
                consider(place, BG_AB_NodePositions[place][0], BG_AB_NodePositions[place][1]);
            hold.CaptureMs = static_cast<uint32>(BG_AB_FLAG_CAPTURING_TIME.count());
            break;
        case BATTLEGROUND_AV:
            for (auto const& [place, target] : AVNodeMovementTargets)
                consider(place, target.pos.GetPositionX(), target.pos.GetPositionY());
            hold.CaptureMs = hold.Place == BG_AV_NODES_SNOWFALL_GRAVE ? BG_AV_SNOWFALL_FIRSTCAP : BG_AV_CAPTIME;
            break;
        case BATTLEGROUND_IC:
            for (uint8 place = 0; place < MAX_NODE_TYPES; ++place)
                if (GameObject const* banner =
                        bg->GetBGObject(static_cast<BattlegroundIC*>(bg)->GetICNodePoint(place).gameobject_type))
                    consider(place, banner->GetPositionX(), banner->GetPositionY());
            hold.CaptureMs = BANNER_STATE_CHANGE_TIME;
            break;
        default:
            break;
    }
}

uint32 DeathsOf(Battleground const* bg, Player const* bot)
{
    auto const score = bg->GetPlayerScores()->find(bot->GetGUID().GetCounter());
    return score == bg->GetPlayerScores()->end() ? 0 : score->second->GetDeaths();
}

FlagRules::Hold& HoldOf(PlayerbotAI* botAI)
{
    return botAI->GetAiObjectContext()->GetValue<FlagRules::Hold>("place hold")->RefGet();
}

std::vector<char const*> const& InstantHits(uint8 playerClass)
{
    static std::vector<char const*> const none;
    static std::unordered_map<uint8, std::vector<char const*>> const hits = {
        {CLASS_WARRIOR, {"mortal strike", "bloodthirst", "heroic throw"}},
        {CLASS_PALADIN, {"judgement of light", "judgement of wisdom", "hammer of wrath"}},
        {CLASS_HUNTER, {"arcane shot", "mongoose bite"}},
        {CLASS_ROGUE, {"sinister strike", "hemorrhage", "deadly throw"}},
        {CLASS_PRIEST, {"shadow word: death"}},
        {CLASS_DEATH_KNIGHT, {"icy touch", "plague strike", "death coil"}},
        {CLASS_SHAMAN, {"earth shock", "flame shock", "frost shock"}},
        {CLASS_MAGE, {"fire blast", "ice lance"}},
        {CLASS_WARLOCK, {"shadowburn", "death coil"}},
        {CLASS_DRUID, {"moonfire", "mangle (cat)", "mangle (bear)", "claw"}}};
    auto const it = hits.find(playerClass);
    return it == hits.end() ? none : it->second;
}
}  // namespace

GameObject* PlaceHold::CapturedBy(Unit const* unit)
{
    for (CurrentSpellTypes const type : {CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL})
        if (Spell const* spell = unit->GetCurrentSpell(type))
            if (spell->m_spellInfo && spell->m_spellInfo->Id == SPELL_CAPTURE_BANNER)
                return spell->m_targets.GetGOTarget();
    return nullptr;
}

void PlaceHold::Take(PlayerbotAI* botAI, GameObject const* flag)
{
    Player* bot = botAI->GetBot();
    Battleground* bg = bot->GetBattleground();
    if (!bg || !flag)
        return;

    FlagRules::Hold next;
    Identify(bg, flag, next);
    if (!next.CaptureMs)
        return;

    next.Match = bg->GetInstanceID();
    next.SinceMs = getMSTime();
    next.Deaths = DeathsOf(bg, bot);
    next.X = flag->GetPositionX();
    next.Y = flag->GetPositionY();
    next.Z = flag->GetPositionZ();
    FlagRules::Take(HoldOf(botAI), next);
}

bool PlaceHold::Keeps(PlayerbotAI* botAI)
{
    Player* bot = botAI->GetBot();
    Battleground* bg = bot->GetBattleground();
    FlagRules::Hold& hold = HoldOf(botAI);
    if (!bg || !hold.Active)
        return false;

    // A hold of another match names a place of another map
    bool const sameMatch = hold.Match == bg->GetInstanceID();
    return FlagRules::KeepsGoal(hold,
                                sameMatch ? StateOf(bg, hold.Place, bot->GetTeamId()) : FlagRules::PlaceNow::NotOurs,
                                bg->GetInstanceID(), DeathsOf(bg, bot), getMSTime());
}

Unit* PlaceHold::EnemyAtFlag(PlayerbotAI* botAI, GameObject const* flag, float around)
{
    Player* bot = botAI->GetBot();
    std::vector<Unit*> units;
    std::vector<FlagRules::Enemy> enemies;
    for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("nearest enemy players")->Get())
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!unit || IsUnavailableCombatTarget(bot, unit))
            continue;

        FlagRules::Enemy enemy;
        enemy.Visible = bot->CanSeeOrDetect(unit);
        enemy.Capturing = CapturedBy(unit) != nullptr;
        enemy.Controlled = unit->HasBreakableByDamageCrowdControlAura();
        enemy.ToBot = bot->GetDistance(unit);
        if (flag)
            enemy.ToFlag = unit->GetDistance(flag);
        units.push_back(unit);
        enemies.push_back(enemy);
    }
    std::optional<size_t> const pick = FlagRules::PickEnemy(enemies, around);
    return pick ? units[*pick] : nullptr;
}

bool PlaceHold::MayFollow(PlayerbotAI* botAI, Unit const* enemy)
{
    if (!enemy || !Keeps(botAI))
        return true;
    FlagRules::Hold const& hold = HoldOf(botAI);
    return FlagRules::MayFollow(enemy->GetExactDist2d(hold.X, hold.Y));
}

namespace
{
constexpr float AT_THE_FIGHT = 60.0f;
}

bool PlaceHold::RidesOn(PlayerbotAI* botAI, bool isJoining)
{
    Player* const bot = botAI->GetBot();
    if (!bot->InBattleground() || bot->IsInCombat())
        return false;

    std::optional<BgSide::Task> const task =
        botAI->GetAiObjectContext()->GetValue<std::optional<BgSide::Task>>("side task")->Get();
    if (task && task->GivesWay)
        return true;
    return task && task->RideOn > (isJoining ? 1 : 0) && !task->WaitsAt &&
           bot->GetExactDist2d(task->At.X, task->At.Y) > AT_THE_FIGHT;
}

bool PlaceHold::IsOnTheWay(PlayerbotAI* botAI, Unit const* enemy)
{
    std::optional<BgSide::Task> const task =
        botAI->GetAiObjectContext()->GetValue<std::optional<BgSide::Task>>("side task")->Get();
    return enemy && task && (task->GivesWay || enemy->GetExactDist2d(task->At.X, task->At.Y) > AT_THE_FIGHT);
}

std::optional<Position> PlaceHold::WayBack(PlayerbotAI* botAI)
{
    FlagRules::Hold const& hold = HoldOf(botAI);
    if (!Keeps(botAI) || FlagRules::MayFollow(botAI->GetBot()->GetExactDist2d(hold.X, hold.Y)))
        return {};
    return Position(hold.X, hold.Y, hold.Z);
}

bool PlaceHold::HitNow(PlayerbotAI* botAI, Unit* enemy)
{
    for (char const* spell : InstantHits(botAI->GetBot()->getClass()))
        if (botAI->CanCastSpell(spell, enemy) && botAI->CastSpell(spell, enemy))
            return true;
    return false;
}
