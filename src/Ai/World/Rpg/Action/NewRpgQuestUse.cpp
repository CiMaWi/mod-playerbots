/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <list>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>

#include "AttackersValue.h"
#include "BotMotion.h"
#include "Creature.h"
#include "GameObject.h"
#include "Item.h"
#include "ItemUse.h"
#include "ItemUseIndex.h"
#include "Log.h"
#include "NewRpgAction.h"
#include "NewRpgHelpers.h"
#include "NewRpgInfo.h"
#include "NewRpgInternal.h"
#include "NewRpgSoughtTarget.h"
#include "ObjectGuid.h"
#include "ObjectMgr.h"
#include "PlannerIndexViews.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "QuestExecRules.h"
#include "QuestFetchRules.h"
#include "QuestFieldExec.h"
#include "QuestIndex.h"
#include "QuestUseExecRules.h"
#include "SpellAuraEffects.h"
#include "Steering.h"
#include "Timer.h"
#include "UpkeepNeedRules.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"

// WT35b: a quest item used at the target of the objective's use rule (QuestUseRules.h, the one source): the bot seeks
// a creature of the rule, alive or lying dead as it wants, or an object of it (an item on an object, a lock's key, a
// spell focus), walks into the spell's range and asks the item-use framework with the caller quest (the game's own use
// handler casts it). A class spell rule is the bot's own cast at the creature. A timed use is waited for, the bot's AI
// held through its channel; the quest log says whether it counted; a refusal waiting cannot change closes the need with
// its cause word (CloseWorked, QuestUseExecRules.h)
namespace
{
using Planner::QuestExec::UseAct;
using Planner::QuestExec::UseSeen;

constexpr uint32 QUEST_USE_RETRY_MS = 1500;  // between two requests at one target after a retriable refusal
constexpr uint8 BEFORE_USE_ATTACKS = 8;      // attacks begun at one target before its use; over it, it is passed over

// A quest_exec decision row (world-log.md): ref is the quest
void Trace(Player* bot, std::string_view choice, std::string_view reason, float value, uint32 questId,
           WorldLogFormat::Alternatives const& alternatives = {})
{
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, choice, reason, value, alternatives, questId);
}

// The quest_use decision row (world-log.md): one per request or refusal, with its result word
void TraceUse(Player* bot, Planner::QuestUseRule const& rule, std::string_view result, float yards, uint32 entry)
{
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestUse, rule.itemId ? "item" : "spell", result, yards,
                       {{rule.itemId ? "item" : "spell", static_cast<float>(rule.itemId ? rule.itemId : rule.spellId)},
                        {"entry", static_cast<float>(entry)},
                        {"kind", static_cast<float>(static_cast<uint8>(rule.kind))}},
                       rule.questId);
}

bool HasSpellScript(uint32 spellId, std::string_view name)
{
    SpellScriptsBounds const bounds = sObjectMgr->GetSpellScriptsBounds(spellId);
    for (auto itr = bounds.first; itr != bounds.second; ++itr)
        if (sObjectMgr->GetScriptName(itr->second) == name)
            return true;
    return false;
}

// The bot holds a beast that a quest's rod tamed
bool HoldsQuestBeast(Player* bot)
{
    Unit* const charm = bot->GetCharm();
    if (!charm)
        return false;
    for (AuraEffect const* effect : charm->GetAuraEffectsByType(SPELL_AURA_MOD_CHARM))
        if (effect->GetCasterGUID() == bot->GetGUID() && HasSpellScript(effect->GetId(), "spell_hun_taming_the_beast"))
            return true;
    return false;
}

// Questing-coverage WQC7: the core refuses a tame while an earlier quest's beast is still held; it is let go as a
// player dismisses it. No other charm ends
void LetBeastGo(Player* bot, Planner::QuestUseRule const& rule, float yards, uint32 questId)
{
    if (HasSpellScript(rule.spellId, "spell_hun_tame_beast") && NewRpgInternal::LetQuestBeastGo(bot))
        Trace(bot, "released", "use", yards, questId);
}

// The rule this bot works the step's objective by; null with a word when it holds no rule's item (or knows no rule's
// spell), null without one while the index is not there. `index` keeps the rule alive for the tick
Planner::QuestUseRule const* RuleFor(Player* bot, NewRpgInfo::DoQuest const& data,
                                     std::shared_ptr<Planner::QuestIndex const>& index, char const*& word)
{
    word = nullptr;
    index = Planner::Quests();
    Planner::QuestRecord const* record = index ? index->Find(data.questId) : nullptr;
    uint32 const objective = Planner::QuestExec::ObjectiveOf(data.place);
    if (!record || objective >= Planner::QuestExec::ObjectiveCount(*record))
        return nullptr;
    auto const [first, last] = index->uses.RulesFor(data.questId);
    Planner::QuestExec::UsePick const pick = Planner::QuestExec::PickRule(
        first, last, objective < record->objectives.size() ? objective : Planner::USE_COMPLETES_QUEST,
        Planner::QuestExec::ObjectiveAt(*record, objective).useKind,
        [bot](uint32 item) { return bot->HasItemCount(item, 1); }, [bot](uint32 spell) { return bot->HasSpell(spell); },
        data.held.useStep);
    word = pick.word;
    return pick.rule;
}

// The item of the step's use, 0 for a class spell: what a fight's own item use must not answer for
uint32 UsedItem(Player* bot, NewRpgInfo::DoQuest const& data)
{
    std::shared_ptr<Planner::QuestIndex const> index;
    char const* word = nullptr;
    Planner::QuestUseRule const* rule = RuleFor(bot, data, index, word);
    return rule ? rule->itemId : 0;
}

// Whether the uses at the held target go on after the one just done (HandUse::step)
bool GoesOn(NewRpgInfo::DoQuest const& data)
{
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    if (!index)
        return false;
    auto const [first, last] = index->uses.RulesFor(data.questId);
    return Planner::QuestExec::HasNextStep(first, last, Planner::QuestExec::ObjectiveOf(data.place), data.held.useStep);
}

// WT35g: what the use of the step's objective brings forth (QuestObjective::brings); Credit without the index
Planner::UseBrings BringsOf(NewRpgInfo::DoQuest const& data)
{
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    Planner::QuestRecord const* record = index ? index->Find(data.questId) : nullptr;
    uint32 const objective = Planner::QuestExec::ObjectiveOf(data.place);
    return record && objective < Planner::QuestExec::ObjectiveCount(*record)
               ? Planner::QuestExec::ObjectiveAt(*record, objective).brings
               : Planner::UseBrings::Credit;
}

// The kind of target the step's objective is used on
Planner::UseKind KindOf(NewRpgInfo::DoQuest const& data)
{
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    Planner::QuestRecord const* record = index ? index->Find(data.questId) : nullptr;
    uint32 const objective = Planner::QuestExec::ObjectiveOf(data.place);
    return record && objective < Planner::QuestExec::ObjectiveCount(*record)
               ? Planner::QuestExec::ObjectiveAt(*record, objective).useKind
               : Planner::UseKind::UnitAlive;
}

// WT35g: a chain whose use spent its item waits a while for what the use brings forth instead of closing no_item
// (QuestExecRules.h AwaitsBroughtForth); without the index it closes
bool AwaitsBroughtForth(NewRpgInfo::DoQuest const& data, char const* word)
{
    if (!word || std::string_view(word) != Planner::QuestExec::NO_ITEM)
        return false;
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    Planner::QuestRecord const* record = index ? index->Find(data.questId) : nullptr;
    uint32 const objective = Planner::QuestExec::ObjectiveOf(data.place);
    if (!record || objective >= Planner::QuestExec::ObjectiveCount(*record))
        return false;
    uint32 const since = data.chainUse.Of(data.questId, objective) ? GetMSTimeDiffToNow(data.chainUse.at) : UINT32_MAX;
    return Planner::QuestExec::AwaitsBroughtForth(Planner::QuestExec::ObjectiveAt(*record, objective), since);
}

// Questing-coverage: the use has no item now and the world gives another (QuestFetchRules.h): the fetch is next
bool FetchesFirst(Player* bot, NewRpgInfo::DoQuest const& data)
{
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    Planner::QuestRecord const* record = index ? index->Find(data.questId) : nullptr;
    uint32 const objective = Planner::QuestExec::ObjectiveOf(data.place);
    auto const it = bot->getQuestStatusMap().find(data.questId);
    if (!record || !data.quest || objective >= Planner::QuestExec::ObjectiveCount(*record) ||
        it == bot->getQuestStatusMap().end())
        return false;
    return Planner::QuestFetch::Waits(Planner::QuestExec::ObjectiveAt(*record, objective), [&](int32 slot)
                                      { return Planner::LogSlotOpen(bot, data.quest, it->second, slot); });
}

bool WantsDead(Planner::QuestUseRule const& rule) { return rule.kind == Planner::UseKind::UnitDead || rule.mustBeDead; }

// Dead, or lying as dead (a quest's corpse that is a living creature with the dead stand state or flag)
bool LiesDead(Creature const* creature)
{
    return !creature->IsAlive() || creature->getStandState() == UNIT_STAND_STATE_DEAD ||
           creature->HasDynamicFlag(UNIT_DYNFLAG_DEAD);
}

// The use's spell in the index, null for an object itself used
Planner::UseSpell const* SpellOf(Planner::QuestIndex const* index, Planner::QuestUseRule const& rule)
{
    return index && rule.spellId ? index->uses.Spell(rule.spellId) : nullptr;
}

// The nearest creature the spell does not take near its caster that the bot may fight, null without one
Creature* BlockerOf(Player* bot, Planner::UseSpell const* spell)
{
    if (!spell)
        return nullptr;
    for (auto const& [entry, yards] : spell->blockers)
        if (Creature* creature = bot->FindNearestCreature(entry, yards); creature && SoughtTarget::Open(bot, creature))
            return creature;
    return nullptr;
}

// How near a creature the rule's use is made: from the floor under one that hangs over it (UseReach)
float ReachOf(Planner::QuestUseRule const& rule, Planner::UseSpell const* spell, Creature const* creature)
{
    float const z = creature->GetPositionZ();
    float const ground = creature->GetMapHeight(creature->GetPositionX(), creature->GetPositionY(), z);
    return Planner::QuestExec::UseReach(rule.rangeYards, ground > INVALID_HEIGHT ? std::max(z - ground, 0.0f) : 0.0f,
                                        spell ? spell->minYards : 0.0f);
}

UseSeen See(Player* bot, NewRpgInfo::DoQuest const& data, Planner::QuestUseRule const& rule,
            Planner::UseSpell const* spell, Creature* creature)
{
    UseSeen seen;
    seen.pending = ItemUse::Pending(bot);
    if (!creature || !creature->IsInWorld())
        return seen;
    seen.present = true;
    seen.dead = LiesDead(creature);
    seen.wantDead = WantsDead(rule);
    seen.passed = Planner::QuestExec::Remembered(data.passed, creature->GetGUID()) ||
                  Planner::QuestExec::Remembered(data.sightLeft, creature->GetGUID());
    seen.strong =
        spell && Planner::QuestExec::TooStrong(spell->weakPct, creature->GetHealth(), creature->GetMaxHealth());
    seen.foe = Planner::QuestExec::NeedsFight(seen) && SoughtTarget::Open(bot, creature);
    // WT35b: q9303's inoculation credits the caster whose aura ends first; a second bot's use on the same owlkin
    // read as used and never counted. A player does not use a quest item on a target another one is working on
    seen.taken = rule.itemId && rule.spellId && creature->HasAura(rule.spellId) &&
                 !creature->HasAura(rule.spellId, bot->GetGUID());
    seen.close = spell && bot->GetDistance(creature) < spell->minYards;
    seen.inReach = bot->GetDistance(creature) <= ReachOf(rule, spell, creature) && bot->IsWithinLOSInMap(creature);
    return seen;
}

// An object of an object or focus rule: spawned; never dead. Reach by distance only (the small reach of an object rule;
// an object's own model may stand between the bot and its centre). One left for sight (QS29) counts as passed over
UseSeen SeeObject(Player* bot, NewRpgInfo::DoQuest const& data, Planner::QuestUseRule const& rule, GameObject* go)
{
    UseSeen seen;
    seen.pending = ItemUse::Pending(bot);
    if (!go || !go->IsInWorld() || !go->isSpawned())
        return seen;
    seen.present = true;
    seen.taken = go->HasGameObjectFlag(GO_FLAG_IN_USE);
    seen.passed = Planner::QuestExec::Remembered(data.passed, go->GetGUID()) ||
                  Planner::QuestExec::Remembered(data.sightLeft, go->GetGUID());
    seen.inReach = bot->GetDistance(go) <= Planner::QuestExec::UseReach(rule.rangeYards);
    return seen;
}

// The request as the item record's shape aims it (INTERFACE 6.1), with the rule's spell: at the bot (an item used
// near its target, at a focus), at the target's spot, else at the target itself, the creature or the object
ItemUse::Request RequestFor(Item* item, Creature* creature, GameObject* go, Planner::QuestUseRule const& rule)
{
    ItemUse::Shape shape = go ? ItemUse::Shape::Object : ItemUse::Shape::AnyUnit;
    for (ItemUse::Record const& record : ItemUseIndex::Get().OfItem(rule.itemId))
        if (record.spellId == rule.spellId)
            shape = record.shape;
    ItemUse::Request request;
    switch (Planner::QuestExec::AimOf(shape))
    {
        case Planner::QuestExec::UseAim::Self:
            request = ItemUse::OnSelf(item, ItemUse::Caller::Quest);
            break;
        case Planner::QuestExec::UseAim::Spot:
            request = go ? ItemUse::AtSpot(item, *go, ItemUse::Caller::Quest)
                         : ItemUse::AtSpot(item, *creature, ItemUse::Caller::Quest);
            break;
        default:
            if (go)
                request = ItemUse::OnObject(item, go, ItemUse::Caller::Quest);
            else
            {
                request = ItemUse::OnUnit(item, creature, ItemUse::Caller::Quest);
                request.target.dead = WantsDead(rule);
            }
            break;
    }
    request.spellId = rule.spellId;
    return request;
}

// The use that may have spent its item: AwaitsBroughtForth counts from it
void NoteUse(NewRpgInfo::DoQuest& data)
{
    data.chainUse = {data.questId, Planner::QuestExec::ObjectiveOf(data.place), getMSTime()};
}

// Questing-2 QS29: the held target goes into the status's left set (its pass-over follows)
void LeaveTarget(NewRpgInfo::DoQuest& data)
{
    Planner::QuestExec::Leave(data.sightLeft, data.sightLeftNext, data.held.targetGuid);
}
}  // namespace

bool NewRpgInternal::LetQuestBeastGo(Player* bot)
{
    if (!HoldsQuestBeast(bot))
        return false;
    bot->StopCastingCharm();
    return true;
}

bool NewRpgDoQuestAction::SeekUse(NewRpgInfo::DoQuest& data, float maxYards, uint32 only)
{
    std::shared_ptr<Planner::QuestIndex const> index;
    char const* word = nullptr;
    Planner::QuestUseRule const* rule = RuleFor(bot, data, index, word);
    if (!rule)
    {
        // A chain's spent item: the place is kept while what the use brought forth comes (the scan finds it). An item
        // still to fetch: the order's next count drops the use until it is there. Else there is nothing to use: the
        // need closes before any walk (no item is handed out, PLAN 4 WT35b)
        if (word && !AwaitsBroughtForth(data, word) && !FetchesFirst(bot, data))
            CloseWorked(data, word);
        return false;
    }

    // The nearest target the verdict does not skip, of the picked kind when the rule lists it (questing-2 QS25b); a
    // pending use of another caller does not hide one
    std::vector<uint32> picked;
    if (Planner::QuestFieldExec::Lists(rule->entries, only))
        picked.assign(1, only);
    std::vector<uint32> const& entries = picked.empty() ? rule->entries : picked;
    float const range = std::min(maxYards, sPlayerbotAIConfig.SightDistance);
    WorldObject* nearest = nullptr;
    float nearestYards = range;
    bool nearestFights = true;  // any target comes before none
    Planner::UseSpell const* spell = SpellOf(index.get(), *rule);
    std::shared_ptr<Planner::NodeTargets const> const nodes = Planner::Nodes();
    auto const consider = [&](WorldObject* target, UseSeen seen)
    {
        if (SkipListed(data, target) || !OnOrder(data, target, nodes.get()))
            return;  // questing WQ20: one the order does not take (not of its place, off the way)
        seen.pending = false;
        // One the use takes as it is comes before one to fight first (a corpse before the living)
        float const yards = bot->GetDistance(target);
        bool const fights = Planner::QuestExec::NeedsFight(seen);
        bool const usable =
            Planner::QuestExec::UseVerdict(seen) != UseAct::Skip && yards < range && !LeavesCovered(target);
        if (usable && std::tie(fights, yards) < std::tie(nearestFights, nearestYards))
        {
            nearest = target;
            nearestYards = yards;
            nearestFights = fights;
        }
    };
    std::size_t candidates = 0;
    if (Planner::QuestExec::UsesObject(rule->kind))
    {
        std::list<GameObject*> objects;
        bot->GetGameObjectListWithEntryInGrid(objects, entries, range);
        for (GameObject* go : objects)
            consider(go, SeeObject(bot, data, *rule, go));
        candidates = objects.size();
    }
    else
    {
        std::list<Creature*> creatures;
        bot->GetCreatureListWithEntryInGrid(creatures, entries, range);
        for (Creature* creature : creatures)
            consider(creature, See(bot, data, *rule, spell, creature));
        candidates = creatures.size();
    }
    if (!nearest)
        return false;

    data.held.targetGuid = nearest->GetGUID();
    data.askMs = 0;  // a target taken ends the look's asking (AV8c)
    ResetWalk(data);
    data.held.targetPos =
        WorldPosition(bot->GetMapId(), nearest->GetPositionX(), nearest->GetPositionY(), nearest->GetPositionZ());
    data.held.engagedMs = 0;
    data.held.ticking = false;
    data.held.attackCalls = 0;  // QS28: a use target the use turns into a foe is attacked under this hold
    data.held.attackedAt = 0;
    data.held.actedAt = 0;
    data.held.useTries = 0;
    data.held.useAskedAt = 0;
    data.held.usePending = false;
    data.held.useStep = 0;
    data.held.useInFight = false;
    data.held.useOthers = candidates > 1;
    data.held.sightPoints = 0;
    data.held.repointAt = 0;
    Trace(bot, "hold", "use", nearestYards, data.questId,
          {{"entry", static_cast<float>(nearest->GetEntry())}, {"candidates", static_cast<float>(candidates)}});
    return true;
}

bool NewRpgDoQuestAction::EngageUse(NewRpgInfo::DoQuest& data)
{
    // A fight holds the engagement; the combat actions fight. The pursuit clock bounds the waits in reach, the walk
    // has its stall bound (WalkOn)
    if (bot->IsInCombat())
        return false;
    uint32 const sinceLast = data.lastEngage ? GetMSTimeDiffToNow(data.lastEngage) : 0;
    data.lastEngage = getMSTime();
    data.chainUse.Engaged(data.questId, Planner::QuestExec::ObjectiveOf(data.place), data.lastEngage);
    uint32 const entry = data.held.targetGuid.GetEntry();

    // The pending and held uses need no rule: a use may spend its item (a vessel), the hold still waits for the credit
    if (data.held.usePending)
    {
        Planner::QuestExec::Pursue(data.held.engagedMs, data.held.ticking, false, true, sinceLast);
        // A timed use: no second request while it runs; its end is the framework's ItemUse row
        if (ItemUse::Pending(bot))
            return true;
        data.held.usePending = false;
        if (ItemUse::LastInterrupted(bot, UsedItem(bot, data)) &&
            ++data.held.useTries < Planner::QuestExec::USE_RETRIES)
        {
            data.held.useAskedAt = getMSTime();  // stands still and asks again
            return true;
        }
        data.held.actedAt = getMSTime();
        return true;
    }
    if (data.held.actedAt)
    {
        // Used: held for the credit, then written off; the log says whether it counted, the seek takes the next
        uint32 const since = GetMSTimeDiffToNow(data.held.actedAt);
        if (since < Planner::QuestExec::HoldMs(data.held.useHoldMs) || bot->IsNonMeleeSpellCast(false))
            return true;
        // the target as the hold leaves it: a use whose credit transforms its target shows the script ran
        Unit const* held = botAI->GetUnit(data.held.targetGuid);
        LOG_DEBUG("playerbots", "[New RPG] {} quest {}: use on {} held {} ms, target now {} {} at {:.1f} yd",
                  bot->GetName(), data.questId, entry, since, held ? held->GetEntry() : 0,
                  held ? (held->IsAlive() ? "alive" : "dead") : "gone", held ? bot->GetDistance(held) : 0.0f);
        uint32 const now = held ? held->GetEntry() : 0;
        if (held && GoesOn(data))
        {
            ++data.held.useStep;
            data.held.actedAt = 0;
            data.held.useTries = 0;
            data.held.useAskedAt = 0;
            Trace(bot, "use_step", "use", since / 1000.0f, data.questId,
                  {{"entry", static_cast<float>(entry)}, {"step", static_cast<float>(data.held.useStep)}});
            return true;
        }
        Trace(bot, "use_done", "use", since / 1000.0f, data.questId,
              {{"entry", static_cast<float>(entry)}, {"now", static_cast<float>(now)}});
        // A focus serves every use its spell needs (q10723's three totems)
        if (KindOf(data) != Planner::UseKind::Focus && Planner::QuestExec::PassesUsed(BringsOf(data), entry, now))
            Planner::QuestExec::Remember(data.passed, data.passedNext, data.held.targetGuid);
        ClearTarget(data);
        return true;
    }

    std::shared_ptr<Planner::QuestIndex const> index;
    char const* word = nullptr;
    Planner::QuestUseRule const* rule = RuleFor(bot, data, index, word);
    if (!rule)
    {
        if (word && !AwaitsBroughtForth(data, word))
            CloseWorked(data, word);
        else
            ClearTarget(data);
        return true;
    }
    GameObject* go = data.held.targetGuid.IsGameObject() ? botAI->GetGameObject(data.held.targetGuid) : nullptr;
    Unit* unit = go ? nullptr : botAI->GetUnit(data.held.targetGuid);
    Creature* creature = unit ? unit->ToCreature() : nullptr;
    WorldObject* target = go ? static_cast<WorldObject*>(go) : creature;
    float const yards = target ? bot->GetDistance(target) : 0.0f;
    Planner::UseSpell const* spell = SpellOf(index.get(), *rule);
    float const reach = creature ? ReachOf(*rule, spell, creature) : Planner::QuestExec::UseReach(rule->rangeYards);

    UseSeen seen = go ? SeeObject(bot, data, *rule, go) : See(bot, data, *rule, spell, creature);
    Creature* const blocker = seen.inReach && !seen.pending ? BlockerOf(bot, spell) : nullptr;
    seen.blocked = blocker != nullptr;
    UseAct const act = Planner::QuestExec::UseVerdict(seen);
    Planner::QuestExec::Pursue(data.held.engagedMs, data.held.ticking, false, act != UseAct::Walk, sinceLast);
    if (act == UseAct::Wait)
        return true;
    if (act == UseAct::Skip)
    {
        // Gone, taken by another player's use or not (yet) in the life state the rule wants: not remembered, the
        // seek takes it again once it is free
        Trace(bot, "pass_over",
              !target      ? "gone"
              : seen.taken ? "taken"
              : seen.close ? "close"
                           : "life",
              data.held.engagedMs / 1000.0f, data.questId, {{"entry", static_cast<float>(entry)}});
        ClearTarget(data);
        return true;
    }
    if (Planner::QuestExec::PursuitOver(data.held.engagedMs))
    {
        PassOver(data, "clock");
        return true;
    }
    // Questing-2 QS29: after a sight refusal at the object the use waits until the bot stands on another point of it
    // (the refused ones avoided), and is asked from there; no free point (quiet: no Stuck row, no place refused), or
    // the walk over its bound, leaves the object
    bool repointed = false;
    if (data.held.repointAt)
    {
        bool const late = GetMSTimeDiffToNow(data.held.repointAt) > Planner::QuestExec::REPOINT_MS;
        ::GoTo::Answer const answer =
            late ? ::GoTo::Answer::Failed : Approach(data.held.targetGuid, reach, false, true, data.held.SightAvoid());
        if (answer == ::GoTo::Answer::Failed)
        {
            Trace(bot, "repoint", late ? "time" : "no_point", static_cast<float>(data.held.sightPoints), data.questId,
                  {{"entry", static_cast<float>(entry)}});
            LeaveTarget(data);
            PassOver(data, Planner::QuestExec::GiveUpWord(ItemUse::Cause::Sight));
            return true;
        }
        if (answer != ::GoTo::Answer::There)
            return true;
        data.held.repointAt = 0;
        repointed = true;
    }
    // A creature inside a model (an invisible marker) is never in sight: at its stand point the use is asked, and the
    // core's own check answers it. One in sight with no stand point near it (a pit, an orb in the air) is used from
    // here where the spell's range allows
    bool blind = false;
    if (creature && act == UseAct::Walk && !Planner::QuestExec::NeedsFight(seen) &&
        yards <= std::max(reach, rule->rangeYards - Planner::QuestExec::USE_REACH_MARGIN_YARDS))
    {
        bool stalled = false;
        ::GoTo::Answer const approach =
            Approach(data.held.targetGuid, reach, false, false, data.held.SightAvoid(), &stalled);
        if (stalled)
        {
            PassStalled(data, yards, entry);
            return true;
        }
        blind = (approach == ::GoTo::Answer::There && yards <= reach) ||
                (approach == ::GoTo::Answer::Failed && bot->IsWithinLOSInMap(creature));
    }
    // A living foe that joins the fight before the bot is there takes the use in the fight
    if (creature && rule->itemId && !WantsDead(*rule) && !Planner::QuestExec::NeedsFight(seen) &&
        SoughtTarget::Open(bot, creature) && AttackersValue::IsPossibleTarget(creature, bot))
    {
        data.held.useInFight = true;
        data.held.useWeak = false;
    }
    if (act == UseAct::Walk && !repointed && !blind)
    {
        data.held.targetPos =
            WorldPosition(bot->GetMapId(), target->GetPositionX(), target->GetPositionY(), target->GetPositionZ());
        return WalkOn(data, data.held.targetPos, yards, true, entry, reach);
    }

    ResetWalk(data);
    if (act == UseAct::Fight)
        return FightBeforeUse(data, Planner::QuestExec::NeedsFight(seen) ? creature : blocker, spell && spell->weakPct);
    if (bot->isMoving())
        BotMotion::Stop(botAI, *bot);
    // Off the mount and on with the use in the same step, as at an object: the mount action could mount the bot again
    // before the next one
    if (bot->IsMounted())
    {
        bot->RemoveAurasByType(SPELL_AURA_MOUNTED);
        Trace(bot, "dismount", "use", yards, data.questId);
    }
    if (NewRpgHelpers::RealShapeshift(bot))
    {
        bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);  // the framework refuses a use in one (form)
        return true;
    }
    if (data.held.useAskedAt && GetMSTimeDiffToNow(data.held.useAskedAt) < std::max(QUEST_USE_RETRY_MS, data.useWaitMs))
    {
        // QT9: the pursuit's clock holds through a cooldown, which ends by itself
        if (data.useWaitMs > QUEST_USE_RETRY_MS)
            data.held.ticking = false;
        return true;
    }
    data.held.useAskedAt = getMSTime();
    data.useWaitMs = 0;
    data.held.useHoldMs = rule->waitMs;
    if (!rule->itemId)
    {
        // A class spell: the bot's own cast at the creature (custom logic, item-use INTERFACE 6.6); the hold waits out
        // its cast time, the log says whether it counted
        bool const cast = creature && botAI->CastSpell(rule->spellId, creature);
        LOG_DEBUG("playerbots", "[New RPG] {} casts {} on {} for quest {}: {}", bot->GetName(), rule->spellId, entry,
                  data.questId, cast ? "cast" : "refused");
        TraceUse(bot, *rule, cast ? "used" : Planner::QuestExec::CAST_REFUSED, yards, entry);
        if (cast)
            data.held.actedAt = getMSTime();
        else if (Planner::QuestExec::AfterCast(data.held.useTries) == Planner::QuestExec::Refusal::PassOver)
            PassOver(data, "cast");
        else
            ++data.held.useTries;
        return true;
    }
    Item* item = bot->GetItemByEntry(rule->itemId);
    if (!item)
    {
        if (FetchesFirst(bot, data))
        {
            ClearTarget(data);
            return true;
        }
        CloseWorked(data, Planner::QuestExec::NO_ITEM);
        return true;
    }
    LetBeastGo(bot, *rule, yards, data.questId);
    ItemUse::UseResult const result = ItemUse::Use(bot, RequestFor(item, creature, go, *rule));
    LOG_DEBUG("playerbots", "[New RPG] {} uses quest item {} on {} for quest {}: outcome {} cause {}", bot->GetName(),
              rule->itemId, entry, data.questId, static_cast<uint32>(result.outcome), ItemUse::CauseWord(result.cause));
    TraceUse(bot, *rule, Planner::QuestExec::UseRowWord(result.outcome, result.cause), yards, entry);
    switch (result.outcome)
    {
        case ItemUse::Outcome::Used:
            NoteUse(data);
            data.lastingPasses = 0;
            data.held.actedAt = getMSTime();
            return true;
        case ItemUse::Outcome::Pending:
            NoteUse(data);
            data.lastingPasses = 0;
            data.held.usePending = true;
            Trace(bot, "use_pending", "use", yards, data.questId, {{"entry", static_cast<float>(entry)}});
            return true;
        default:
            break;
    }
    switch (Planner::QuestExec::AfterUseRefusal(result.cause, data.held.useTries, go != nullptr, data.held.sightPoints))
    {
        case Planner::QuestExec::Refusal::GiveUp:
            CloseWorked(data, Planner::QuestExec::GiveUpWord(result.cause),
                        Planner::QuestExec::GivesQuestUp(result.cause));
            return true;
        case Planner::QuestExec::Refusal::PassOver:
            if (go && result.cause == ItemUse::Cause::Sight)
                LeaveTarget(data);  // its last stand point refused too
            if (Planner::QuestExec::LastingEnds(result.cause, data.lastingPasses))
                CloseWorked(data, Planner::QuestExec::GiveUpWord(result.cause));
            else
                PassOver(data, Planner::QuestExec::GiveUpWord(result.cause));
            return true;
        case Planner::QuestExec::Refusal::Repoint:
            // QS29: the point it stands on is avoided by the next pick; value the points refused at the object
            if (data.held.sightPoints < data.held.sightRefused.size())
                data.held.sightRefused[data.held.sightPoints] = {bot->GetPositionX(), bot->GetPositionY(),
                                                                 bot->GetPositionZ()};
            ++data.held.sightPoints;
            data.held.repointAt = getMSTime();
            Trace(bot, "repoint", Planner::QuestExec::GiveUpWord(result.cause),
                  static_cast<float>(data.held.sightPoints), data.questId,
                  {{"entry", static_cast<float>(entry)}, {"yards", yards}});
            return true;
        case Planner::QuestExec::Refusal::Wait:
            // QT9: the target is kept and asked again at the cooldown's end; none known: after the retry spacing
            data.useWaitMs = ItemUse::CooldownLeftMs(bot, result.spellId, rule->itemId);
            if (data.useWaitMs)
                botAI->WakeIn(data.useWaitMs);
            return true;
        default:
            ++data.held.useTries;
            return true;
    }
}

bool NewRpgDoQuestAction::FightBeforeUse(NewRpgInfo::DoQuest& data, Creature* foe, bool useInFight)
{
    if (!AttackersValue::IsPossibleTarget(foe, bot))
    {
        // One in the way that cannot be fought goes by itself; the pursuit's clock bounds the wait
        if (foe->GetGUID() == data.held.targetGuid)
            PassOver(data, "invalid");
        return true;
    }
    Planner::TargetJudgement const judged = Judge(data, foe);
    if (judged == Planner::TargetJudgement::Asked)
        return true;
    if (judged == Planner::TargetJudgement::Pull && Steering::BeginPull(botAI, foe->GetGUID().GetRawValue()))
        return true;
    if (judged == Planner::TargetJudgement::Left || judged == Planner::TargetJudgement::Pull)
    {
        PassOver(data, "left");
        return true;
    }
    if (!data.held.attackedAt)
        data.held.attackedAt = std::max<uint32>(getMSTime(), 1);
    data.useFoe = foe->GetGUID();
    bool const mounted = bot->IsMounted();
    bool const attacked = AttackFoe(data, foe->GetGUID());
    data.useFoe.Clear();
    if (mounted && !bot->IsMounted())
        // Not Trace, as at EngageTarget: no further executor step follows from the dismount
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, "dismount", "attack", bot->GetDistance(foe),
                           {}, data.questId);
    if (attacked)
    {
        data.held.useInFight = useInFight;
        data.held.useWeak = useInFight;
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, "attack", "before_use",
                           static_cast<float>(++data.held.attackCalls),
                           {{"entry", static_cast<float>(foe->GetEntry())}}, data.questId);
    }
    if (data.held.attackCalls >= BEFORE_USE_ATTACKS ||
        (!attacked && Planner::QuestExec::AfterCast(data.held.useTries++) == Planner::QuestExec::Refusal::PassOver))
        PassOver(data, "attack");
    return true;
}

bool NewRpgDoQuestAction::UseInFight(PlayerbotAI* botAI)
{
    Player* bot = botAI->GetBot();
    auto* data = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    if (!data || !data->held.useInFight || !bot->IsInCombat())
        return false;
    if (data->held.usePending)
    {
        if (ItemUse::Pending(bot))
            return true;
        data->held.usePending = false;
        if (!ItemUse::LastInterrupted(bot, UsedItem(bot, *data)))
            data->held.actedAt = std::max<uint32>(getMSTime(), 1);
        else if (++data->held.useTries >= Planner::QuestExec::USE_RETRIES)
        {
            data->held.useInFight = false;  // broken again and again: the fight goes on
            return false;
        }
    }
    if (data->held.actedAt)
    {
        // Used: the foe is left alone while its script answers; then the bot fights on
        if (GetMSTimeDiffToNow(data->held.actedAt) < Planner::QuestExec::HoldMs(data->held.useHoldMs))
            return true;
        data->held.useInFight = false;
        return false;
    }
    Unit* const foe = botAI->GetUnit(data->held.targetGuid);
    if (!foe || !foe->IsAlive())
        return false;
    std::shared_ptr<Planner::QuestIndex const> index;
    char const* word = nullptr;
    Planner::QuestUseRule const* rule = RuleFor(bot, *data, index, word);
    Creature* const creature = foe->ToCreature();
    Planner::UseSpell const* spell = rule ? SpellOf(index.get(), *rule) : nullptr;
    if (data->held.useWeak && spell &&
        Planner::QuestExec::TooStrong(spell->weakPct, foe->GetHealth(), foe->GetMaxHealth()))
        return false;
    if (rule && creature && !data->held.useWeak)
        if (UseSeen const seen = See(bot, *data, *rule, spell, creature);
            Planner::QuestExec::UseVerdict(seen) != UseAct::Use)
            return false;  // not from here: the fight goes on
    // No blow may kill it before the use
    if (bot->GetVictim())
        bot->AttackStop();
    if (bot->GetCurrentSpell(CURRENT_AUTOREPEAT_SPELL))
        bot->InterruptSpell(CURRENT_AUTOREPEAT_SPELL);
    if (data->held.useAskedAt && GetMSTimeDiffToNow(data->held.useAskedAt) < QUEST_USE_RETRY_MS)
        return true;
    data->held.useAskedAt = getMSTime();

    Item* const item = rule && rule->itemId ? bot->GetItemByEntry(rule->itemId) : nullptr;
    if (!item)
    {
        data->held.useInFight = false;
        return false;
    }
    data->held.useHoldMs = rule->waitMs;
    if (bot->isMoving())
        BotMotion::Stop(botAI, *bot);
    LetBeastGo(bot, *rule, bot->GetDistance(foe), data->questId);
    ItemUse::UseResult const result = ItemUse::Use(bot, RequestFor(item, creature, nullptr, *rule));
    TraceUse(bot, *rule, Planner::QuestExec::UseRowWord(result.outcome, result.cause), bot->GetDistance(foe),
             foe->GetEntry());
    if (result.outcome == ItemUse::Outcome::Used || result.outcome == ItemUse::Outcome::Pending)
    {
        NoteUse(*data);
        data->lastingPasses = 0;
    }
    if (result.outcome == ItemUse::Outcome::Used)
        data->held.actedAt = std::max<uint32>(getMSTime(), 1);
    else if (result.outcome == ItemUse::Outcome::Pending)
        data->held.usePending = true;
    else if (result.cause == ItemUse::Cause::Form && NewRpgHelpers::RealShapeshift(bot))
    {
        // Only a spell the form forbids costs the form; the next ask follows at once and this one counts as no try
        bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
        data->held.useAskedAt = 0;
    }
    else if (++data->held.useTries >= Planner::QuestExec::USE_RETRIES)
        data->held.useInFight = false;  // it cannot be used here: the fight goes on
    return true;
}

bool NewRpgDoQuestAction::HoldUseChannel(PlayerbotAI* botAI)
{
    Player* bot = botAI->GetBot();
    auto const* data = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    if (!Planner::QuestExec::HoldsUseChannel(data && data->held.usePending && ItemUse::Pending(bot),
                                             bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL) != nullptr,
                                             UpkeepNeeds::TameBreaksOff(bot->GetHealthPct())))
        return false;
    // The bot stands and channels: no swing or shot at the creature it uses the item on
    if (bot->GetVictim())
        bot->AttackStop();
    if (bot->GetCurrentSpell(CURRENT_AUTOREPEAT_SPELL))
        bot->InterruptSpell(CURRENT_AUTOREPEAT_SPELL);
    return true;
}
