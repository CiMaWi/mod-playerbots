/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "NewRpgQuestGuard.h"

#include <list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "AttackersValue.h"
#include "BotMotion.h"
#include "CellImpl.h"
#include "Creature.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Item.h"
#include "LootObjectStack.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PlannerIndexViews.h"
#include "PlannerService.h"
#include "Player.h"
#include "Playerbots.h"
#include "QuestDef.h"
#include "QuestExecRules.h"
#include "QuestFailRecord.h"
#include "QuestGuardRules.h"
#include "QuestIndex.h"
#include "RpgMemos.h"
#include "Spell.h"
#include "Steering.h"
#include "TargetedMovementGenerator.h"
#include "TemporarySummon.h"
#include "Timer.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"

namespace
{
constexpr float MOVED_YARDS = 1.0f;  // the giver's step between two looks
constexpr float FOE_YARDS = 50.0f;
constexpr float ARENA_YARDS = 90.0f;  // from a giver on the stands to the foe its scene brings out below (q12427)
constexpr float REST_HEALTH = 55.0f;
constexpr float REST_MANA = 30.0f;
constexpr float RESTED = 90.0f;           // a meal begun goes on to here
constexpr float LEAD_REACH_YARDS = 2.0f;  // a follower's quest ends within talking distance of its goal
constexpr uint32 ROUSE_MS = 5000;
constexpr char const* SCENE_LOST = "scene_lost";  // the give-up's cause

void Trace(Player* bot, std::string_view choice, std::string_view reason, float value, uint32 questId,
           WorldLogFormat::Alternatives const& alternatives = {})
{
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, choice, reason, value, alternatives, questId);
}

bool NeedsRest(Player* bot)
{
    bool const mana = bot->getPowerType() == POWER_MANA;
    float const health = bot->GetHealthPct();
    float const power = mana ? bot->GetPowerPct(POWER_MANA) : 100.0f;
    return bot->IsSitState() ? health < RESTED || power < RESTED : health < REST_HEALTH || power < REST_MANA;
}

// Where the quest ends on the bot's map, for a giver the bot leads there; none for one that ends at its giver
WorldPosition EndOf(Player* bot, Planner::QuestRecord const& record, uint32 giver)
{
    WorldPosition end;
    float nearest = 0.0f;
    for (Planner::QuestObjective const& objective : record.objectives)
    {
        if (objective.kind != Planner::ObjectiveKind::Turnin)
            continue;
        for (Planner::AreaPoint const& area : objective.areas)
        {
            if (area.mapId != bot->GetMapId() || area.ender == giver)
                continue;
            float const yards = bot->GetExactDist2d(area.x, area.y);
            if (end == WorldPosition() || yards < nearest)
            {
                end = WorldPosition(area.mapId, area.x, area.y, area.z);
                nearest = yards;
            }
        }
    }
    return end;
}

// What the giver's scene brought out against the bot: a foe of the arena that waits to be fought (q9962)
struct SceneFoeCheck
{
    Player* bot;
    ObjectGuid giver;

    bool operator()(Creature* creature) const
    {
        TempSummon const* const summon = creature->ToTempSummon();
        return summon && summon->GetSummonerGUID() == giver && creature->IsAlive() && creature->IsHostileTo(bot) &&
               bot->IsWithinDistInMap(creature, ARENA_YARDS);
    }
};

bool Follows(Creature* giver, Player* bot)
{
    MotionMaster* const motion = giver->GetMotionMaster();
    if (motion->GetCurrentMovementGeneratorType() != FOLLOW_MOTION_TYPE)
        return false;
    auto const* follow = dynamic_cast<FollowMovementGenerator<Creature> const*>(motion->top());
    return follow && follow->GetTarget() == bot;
}

// Whether the scene has something to give yet: the event or a kill; an item is the executor's work, not the guard's.
// The kills count beside a credited event: its foes may come after it (q434)
bool SceneOpen(Player* bot, uint32 questId, bool eventOnly)
{
    Quest const* const quest = sObjectMgr->GetQuestTemplate(questId);
    auto const it = bot->getQuestStatusMap().find(questId);
    if (!quest || it == bot->getQuestStatusMap().end() || bot->GetQuestStatus(questId) != QUEST_STATUS_INCOMPLETE)
        return false;
    bool open = Planner::LogSlotOpen(bot, quest, it->second, Planner::POI_NONE);
    for (int32 slot = 0; !eventOnly && !open && slot < QUEST_OBJECTIVES_COUNT; ++slot)
        open = Planner::LogSlotOpen(bot, quest, it->second, slot);
    return open;
}

// Whether the bot may turn to this loot now; no loot named: whether it may look for one (planner PQ18)
bool LootsBesideScene(PlayerbotAI* botAI, ObjectGuid loot)
{
    Player* const bot = botAI->GetBot();
    Creature* const giver = ObjectAccessor::GetCreature(*bot, botAI->rpgMemos.scene.giver);
    Planner::QuestGuard::LootSeen seen;
    seen.object = loot.IsGameObject();
    seen.present = giver && giver->IsInWorld() && giver->IsAlive();
    if (seen.present)
    {
        seen.attacked = !giver->getAttackers().empty();
        seen.yards = bot->GetDistance(giver);
        WorldObject const* const target = loot ? ObjectAccessor::GetWorldObject(*bot, loot) : nullptr;
        seen.lootYards = target ? giver->GetDistance(target) : 0.0f;
    }
    return Planner::QuestGuard::MayLoot(seen);
}
}  // namespace

void QuestGuard::Begin(PlayerbotAI* botAI, Quest const* quest, ObjectGuid giver)
{
    Player* const bot = botAI->GetBot();
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    Planner::QuestRecord const* const record = index ? index->Find(quest->GetQuestId()) : nullptr;
    if (!record || !giver.IsCreature() || bot->GetQuestStatus(quest->GetQuestId()) != QUEST_STATUS_INCOMPLETE)
        return;
    bool plays = false;
    std::vector<uint32> foes;
    for (uint32 at = 0; at < Planner::QuestExec::ObjectiveCount(*record); ++at)
    {
        Planner::QuestObjective const& objective = Planner::QuestExec::ObjectiveAt(*record, at);
        if (Planner::QuestExec::WorkOf(objective, static_cast<uint8>(bot->GetTeamId())) !=
            Planner::QuestExec::Work::Escort)
            continue;
        plays = true;
        if (objective.kind == Planner::ObjectiveKind::Kill)
            foes.push_back(objective.target);
    }
    if (!plays)
        return;
    uint32 const now = getMSTime();
    QuestSceneMemo& scene = botAI->rpgMemos.scene;
    scene = {quest->GetQuestId(),   giver,          std::move(foes), EndOf(bot, *record, giver.GetEntry()),
             quest->GetSrcItemId(), {now, now, now}};
    // A chest, vein or herb picked before is let go: the stack offers none while the scene runs
    AiObjectContext* const context = botAI->GetAiObjectContext();
    if (Value<LootObject>* const loot = context->GetValue<LootObject>("loot target");
        loot->Get().guid.IsGameObject() &&
        !context->GetValue<LootObjectStack*>("available loot")->Get()->HasInteraction())
        loot->Set(LootObject());
    Trace(bot, "scene", "begin", 0.0f, scene.quest, {{"entry", static_cast<float>(giver.GetEntry())}});
}

bool QuestSceneTrigger::IsActive() { return botAI->rpgMemos.scene.quest != 0; }

float QuestSceneMultiplier::GetValue(Action* action)
{
    if (!action || !botAI->rpgMemos.scene.quest)
        return 1.0f;
    std::string const name = action->getName();
    if (name.starts_with("new rpg ") || name == "attack anything" || name == "add loot" || name == "add chest loot" ||
        name == "add gathering loot")
        return 0.0f;
    // The loot stands above the guard (6 to 8 against 5.5): held, it leaves the turn to it
    ObjectGuid loot;
    if (name == "loot")
        loot = AI_VALUE(LootObject, "nearest loot").guid;
    else if (name == "move to loot" || name == "open loot")
        loot = AI_VALUE(LootObject, "loot target").guid;
    else if (name != "add all loot")
        return 1.0f;
    return LootsBesideScene(botAI, loot) ? 1.0f : 0.0f;
}

Unit* GuardQuestSceneAction::FoeOf(Creature* giver) const
{
    Unit* nearest = nullptr;
    float nearestYards = 0.0f;
    std::list<Creature*> summoned;
    if (std::vector<uint32> const& foes = botAI->rpgMemos.scene.foes; !foes.empty())
        bot->GetCreatureListWithEntryInGrid(summoned, foes, FOE_YARDS);
    SceneFoeCheck const check{bot, giver->GetGUID()};
    Acore::CreatureListSearcher<SceneFoeCheck const> searcher(bot, summoned, check);
    Cell::VisitObjects(bot, searcher, ARENA_YARDS);
    std::vector<Unit*> units(giver->getAttackers().begin(), giver->getAttackers().end());
    units.insert(units.end(), summoned.begin(), summoned.end());
    for (Unit* unit : units)
    {
        if (!unit->IsInWorld() || !unit->IsAlive() || bot->IsFriendlyTo(unit) || !bot->IsValidAttackTarget(unit) ||
            !AttackersValue::IsPossibleTarget(unit, bot))
            continue;
        float const yards = bot->GetDistance(unit);
        if (!nearest || yards < nearestYards)
        {
            nearest = unit;
            nearestYards = yards;
        }
    }
    return nearest;
}

void GuardQuestSceneAction::Beside(Creature* giver)
{
    if (Steering::Refuses(botAI))
        return;
    if (bot->IsSitState())
        bot->SetStandState(UNIT_STAND_STATE_STAND);
    MotionMaster* const motion = bot->GetMotionMaster();
    if (motion->GetCurrentMovementGeneratorType() == FOLLOW_MOTION_TYPE)
        return;
    motion->Clear();
    BotMotionRules::Order follow;
    follow.word = BotMotionRules::Word::Follow;
    follow.owner = BotMotionRules::Owner::Action;
    follow.target = giver->GetGUID().GetRawValue();
    follow.distance = Planner::QuestGuard::BESIDE_YARDS;
    follow.angle = GetFollowAngle();
    motion->MoveFollow(giver, follow.distance, follow.angle);
    BotMotion::NoteLaunch(botAI, *bot, follow, getName());
}

bool GuardQuestSceneAction::Lead()
{
    WorldPosition const& end = botAI->rpgMemos.scene.end;
    if (bot->IsSitState())
        bot->SetStandState(UNIT_STAND_STATE_STAND);
    // A mount would leave the giver behind
    if (bot->IsMounted())
        bot->RemoveAurasByType(SPELL_AURA_MOUNTED);
    if (bot->isMoving() || bot->GetExactDist(end) <= LEAD_REACH_YARDS)
        return true;
    return MoveTo(end.GetMapId(), end.GetPositionX(), end.GetPositionY(), end.GetPositionZ()) ||
           refusal != Refusal::NoHeight;
}

void GuardQuestSceneAction::Rouse(Creature* giver)
{
    QuestSceneMemo& scene = botAI->rpgMemos.scene;
    Item* const item = scene.item ? bot->GetItemByEntry(scene.item) : nullptr;
    if (!item || GetMSTimeDiffToNow(scene.rousedAt) < ROUSE_MS)
        return;
    scene.rousedAt = getMSTime();
    BotMotion::ForceStop(botAI, *bot);
    SpellCastTargets targets;
    targets.SetUnitTarget(giver);
    bot->CastItemUseSpell(item, targets, 0, 0);
    Trace(bot, "scene", "rouse", bot->GetDistance(giver), scene.quest, {{"item", static_cast<float>(scene.item)}});
}

void GuardQuestSceneAction::End(char const* reason, float yards)
{
    QuestSceneMemo& scene = botAI->rpgMemos.scene;
    Trace(bot, "scene", reason, GetMSTimeDiffToNow(scene.run.startedAt) / 1000.0f, scene.quest,
          {{"entry", static_cast<float>(scene.giver.GetEntry())}, {"yards", yards}});
    scene = {};
    if (bot->GetMotionMaster()->GetCurrentMovementGeneratorType() == FOLLOW_MOTION_TYPE)
        BotMotion::Stop(botAI, *bot, BotMotion::Clearing::Orders);
}

bool GuardQuestSceneAction::Execute(Event /*event*/)
{
    using Planner::QuestGuard::Act;
    QuestSceneMemo& scene = botAI->rpgMemos.scene;
    uint32 const now = getMSTime();
    Creature* const giver = ObjectAccessor::GetCreature(*bot, scene.giver);
    Planner::QuestGuard::Seen seen;
    seen.open = SceneOpen(bot, scene.quest, false);
    seen.present = giver && giver->IsInWorld() && giver->IsAlive();
    Unit* attacker = nullptr;
    if (seen.present)
    {
        seen.yards = bot->GetDistance(giver);
        seen.moving = giver->IsInCombat() || giver->GetExactDist2d(scene.x, scene.y) > MOVED_YARDS;
        attacker = FoeOf(giver);
        seen.attacked = attacker != nullptr;
        seen.needsRest = NeedsRest(bot);
        seen.follows = scene.end != WorldPosition() && Follows(giver, bot);
        scene.x = giver->GetPositionX();
        scene.y = giver->GetPositionY();
        scene.yards = seen.yards;
    }
    bool const died = giver && !giver->IsAlive();
    Act const act = Planner::QuestGuard::Verdict(scene.run, seen, now);
    if (scene.run.movedAt == now)
        Planner::NoteProgress(botAI);
    switch (act)
    {
        case Act::Done:
        {
            QuestStatus const status = bot->GetQuestStatus(scene.quest);
            End(Planner::QuestGuard::EndWord(status == QUEST_STATUS_COMPLETE, status == QUEST_STATUS_INCOMPLETE, died),
                scene.yards);
            return true;
        }
        case Act::Lost:
        {
            // Lost as often as any give-up, the quest is left (QuestLogRules.h GIVE_UP_LIMIT); not once its event came
            Quest const* const quest = sObjectMgr->GetQuestTemplate(scene.quest);
            if (!quest || !quest->HasSpecialFlag(QUEST_SPECIAL_FLAGS_EXPLORATION_OR_EVENT) ||
                SceneOpen(bot, scene.quest, true))
                QuestFailRecord::Note(bot, scene.quest, SCENE_LOST, 0);
            End(died ? "died" : "lost", scene.yards);
            return true;
        }
        case Act::Defend:
            context->GetValue<Unit*>("current target")->Set(attacker);
            bot->SetSelection(attacker->GetGUID());
            if (bot->IsMounted())
                bot->RemoveAurasByType(SPELL_AURA_MOUNTED);
            // Out of sight or already fought: the bot closes up with the giver, where its attacker is, or with a foe
            // that waits elsewhere in the arena (q12427's, 65 yd off and below the stands)
            if (!Attack(attacker))
            {
                if (giver->getAttackers().count(attacker) || bot->IsInCombat())
                    Beside(giver);
                else
                    MoveTo(attacker->GetMapId(), attacker->GetPositionX(), attacker->GetPositionY(),
                           attacker->GetPositionZ());
            }
            return true;
        case Act::Rest:
            return false;
        case Act::CloseUp:
            Beside(giver);
            return true;
        case Act::Lead:
            // An end the bot's search does not reach (q5321: a way of 2,000 yd) is asked once
            if (!Lead())
            {
                QuestFailRecord::Note(bot, scene.quest, SCENE_LOST, 0);
                End("no_way", bot->GetExactDist(scene.end));
            }
            return true;
        case Act::Rouse:
            Rouse(giver);
            return true;
        case Act::Stay:
            // A follower that fell behind is waited for
            if (seen.follows && bot->isMoving())
                BotMotion::Stop(botAI, *bot);
            break;
        case Act::Await:
            break;
    }
    return true;
}
