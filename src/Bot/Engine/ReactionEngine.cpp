/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 *
 * Ported from cmangos/playerbots
 */

#include "ReactionEngine.h"

#include <algorithm>

#include "Action.h"
#include "BotSkill.h"
#include "BotTactics.h"
#include "CandidateRules.h"
#include "CastSource.h"
#include "CombatRecord.h"
#include "CombatTrace.h"
#include "Event.h"
#include "GenericSpellActions.h"
#include "OwnCastAnswer.h"
#include "PerfMonitor.h"
#include "PetCast.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "Queue.h"
#include "SpecRowTrigger.h"
#include "SpecTableStrategy.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Steering.h"
#include "Strategy.h"
#include "TestConstraints.h"
#include "Value.h"
#include "Without.h"

void Reaction::SetAction(Action* inAction)
{
    if (inAction)
    {
        SetDuration(inAction->GetDuration());
        action = inAction;
    }
}

bool Reaction::Update(uint32 elapsed)
{
    duration = duration > elapsed ? duration - elapsed : 0;
    return !IsActive();
}

ReactionEngine::ReactionEngine(PlayerbotAI* botAI, AiObjectContext* factory)
    : Engine(botAI, factory, BOT_STATE_REACTION), aiReactionUpdateDelay(0U)
{
}

ReactionEngine::~ReactionEngine() { ClearCastReactions(); }

void ReactionEngine::Init()
{
    Reset();
    ++buildCount;

    uint32 typeMask = 0;
    targetExcluders.clear();
    for (auto& pair : strategies)
    {
        Strategy* strategy = pair.second;
        typeMask |= strategy->GetType();
        if (strategy->HasTargetExclusions())
            targetExcluders.push_back(strategy);
        strategy->builtFor = state;
        strategy->InitReactionMultipliers(multipliers);
        strategy->InitReactionTriggers(triggers);
        for (auto& iter : strategy->actionNodeFactories.creators)
        {
            actionNodeFactories.creators[iter.first] = iter.second;
        }
    }
    strategyTypeMask.store(typeMask, std::memory_order_relaxed);
}

bool ReactionEngine::FindReaction(bool minimal, bool canControlSelf, OwnCastNow const* own)
{
    if (!IsReacting())
    {
        // Skip on a taxi: handling commands here would consume them, and most reactions can't run anyway.
        if (canControlSelf)
            botAI->HandleCommands();

        ProcessTriggers(minimal);

        // CF.81: while the bot casts or channels in a fight, the combat engine's reaction rows are asked here (the
        // combat engine has them at every other moment); a channel of an AoE row whose count no longer holds ends
        if (own)
        {
            if (!castBuilt || castBuild != botAI->GetCombatEngineBuild())
                BuildCastReactions();
            if (own->channel && AreaChannelEnds(own->spell))
            {
                CombatRecord::StopOwnCast(botAI->GetBot(), own->spell, CastBreak::Reason::AreaEmpty);
                own = nullptr;
            }
            else
                ProcessTriggers(castTriggers, castLists, minimal);
        }

        EnginePass pass = pace.Begin(true, minimal);
        ActionBasket* reactionItem = nullptr;

        int iterations = 0;
        int iterationsPerTick = queue.Size() * sPlayerbotAIConfig.IterationsPerTick;
        do
        {
            reactionItem = queue.Peek();
            if (reactionItem)
            {
                bool const skipReactionPrerequisites = reactionItem->isSkipPrerequisites();
                float reactionRelevance = reactionItem->getRelevance();
                float const reactionRank = reactionRelevance;
                uint8 const reactionMarks = reactionItem->getMarks();
                Event const reactionEvent = reactionItem->getEvent();
                CastSourceScope const castSource(botAI, reactionEvent);

                // Pop() removes the basket Peek() returned and deletes it; the node is ours.
                ActionNode* reactionNode = queue.Pop();
                if (reactionNode)
                {
                    Action* reaction = InitializeAction(reactionNode);
                    // VT17: a test's side plays without this action; its alternatives stand in where it was useful
                    if (reaction && Without::LeavesAction(botAI, *reactionNode))
                    {
                        if (reaction->isUseful() && (canControlSelf || reaction->isUsefulWithoutControl()))
                            MultiplyAndPush(reactionNode->getAlternatives(), reactionRelevance + 0.03f, false,
                                            reactionEvent, "alt");
                        reaction = nullptr;
                    }
                    // A cast reaction breaks the own cast: a Defensive always, an Interrupt where note 1 says so. An
                    // answer the pet casts plays at once and breaks nothing; note 1 weighs a break, so it is not asked
                    CastBreak::Reason breakWhy = CastBreak::Reason::None;
                    bool byPet = false;
                    if (reaction && own)
                    {
                        if (CastAsker const* asker = CastAskerOf(reactionNode->getName()))
                        {
                            breakWhy = asker->asker == CastBreak::Asker::Defensive ? CastBreak::Reason::Defensive
                                                                                   : CastBreak::Reason::Interrupt;
                            byPet = asker->spellId && PetCasts(botAI->GetBot(), asker->spellId->Get());
                            if (!byPet && asker->asker == CastBreak::Asker::Interrupt &&
                                !InterruptBreaksNow(reaction, own->leftMs))
                                reaction = nullptr;
                            // The cast in progress is the answer itself (a Howl of Terror cast with a cast time): a
                            // row never breaks its own spell's cast to start it again (KC11f: a 30 ms stop-start loop).
                            // A spell cast at a unit is the same answer only at the row's unit (OwnCastAnswer.h)
                            SpellInfo const* const ownInfo = own->spell ? own->spell->GetSpellInfo() : nullptr;
                            if (reaction && !byPet && asker->spellId && ownInfo)
                            {
                                uint32 const askId = asker->spellId->Get();
                                uint32 const ownFirst = sSpellMgr->GetFirstSpellInChain(ownInfo->Id);
                                uint32 const askFirst = askId ? sSpellMgr->GetFirstSpellInChain(askId) : 0;
                                bool const needsUnit = ownInfo->NeedsExplicitUnitTarget();
                                // the row's unit is read only for the same spell cast at a unit
                                bool const atRowUnit = ownFirst == askFirst && needsUnit &&
                                                       own->spell->m_targets.GetUnitTarget() == reaction->GetTarget();
                                if (CastBreak::OwnCastAnswers(ownFirst, askFirst, needsUnit, atRowUnit))
                                    reaction = nullptr;
                            }
                        }
                    }
                    asksToBreak = breakWhy != CastBreak::Reason::None && !byPet;
                    if (reaction)
                    {
                        reaction->setRelevance(reactionRelevance);

                        PacePass::Row row;
                        // The questions in their order (CandidateRules::Try), with what this loop does at each
                        auto const useful = [&]
                        { return reaction->isUseful() && (canControlSelf || reaction->isUsefulWithoutControl()); };
                        auto const weigh = [&]
                        {
                            botAI->GetBotSkill().Reactions().NoteAnswer(false);
                            float weighed = reactionRelevance;
                            for (Multiplier* multiplier : multipliers)
                            {
                                weighed *= multiplier->GetValue(reaction);
                                reaction->setRelevance(weighed);
                                if (weighed <= 0.0f)
                                    break;
                            }

                            if (weighed > 0.0f)
                                weighed = ApplyMainEngineMultipliers(reaction, weighed);
                            return weighed;
                        };
                        auto const held = [&]
                        {
                            if (!pass.On())
                                return false;

                            row = pace.RowOf(reaction, reactionRank, reactionMarks);
                            if (pace.Goes(pass, row, reaction))
                                return false;

                            LogAction("R:%s - HELD", reaction->getName().c_str());
                            return true;
                        };
                        // A vetoed reaction is not asked whether it is possible
                        auto const possible = [&]
                        {
                            if (reactionRelevance <= 0.0f)
                                return false;
                            bool const answer = reaction->isPossible();
                            if (!answer)
                                Steering::CastWishRefused(botAI, reaction);
                            return answer;
                        };
                        auto const deferred = [] { return false; };
                        auto const prerequisites = [&]
                        {
                            if (skipReactionPrerequisites ||
                                !MultiplyAndPush(reactionNode->getPrerequisites(), reactionRelevance + 0.02f, false,
                                                 reactionEvent, "prereq", PacePass::MARK_PREREQUISITE))
                                return false;

                            // No row: the trace never counted a reaction row that needed a prerequisite first
                            PushAgain(reactionNode, reactionRelevance + 0.01f, reactionEvent, reactionMarks, -1);
                            return true;
                        };

                        CandidateRules::Outcome const outcome = CandidateRules::Try(
                            reactionRelevance, useful, weigh, held, possible, deferred, prerequisites);
                        if (outcome == CandidateRules::Outcome::Prerequisites)
                        {
                            asksToBreak = false;
                            continue;
                        }

                        if (outcome == CandidateRules::Outcome::Ready)
                        {
                            incomingReaction.SetAction(reaction);
                            incomingRow = row;
                            incomingReaction.SetRow(reactionNode->row);
                            incomingReaction.SetEvent(reactionEvent);
                            incomingReaction.SetBreak(breakWhy, byPet);
                            asksToBreak = false;
                            queue.FreeNode(reactionNode);
                            break;
                        }

                        if (outcome == CandidateRules::Outcome::Impossible)
                            MultiplyAndPush(reactionNode->getAlternatives(), reactionRelevance + 0.03f, false,
                                            reactionEvent, "alt");
                    }

                    asksToBreak = false;
                    queue.FreeNode(reactionNode);
                }
            }
        } while (reactionItem && ++iterations <= iterationsPerTick);

        queue.RemoveExpired();

        return incomingReaction.IsValid();
    }

    return false;
}

float ReactionEngine::ApplyMainEngineMultipliers(Action* reaction, float relevance)
{
    Engine const* mainEngine = botAI->GetCurrentEngine();
    if (!mainEngine || mainEngine == this)
        return relevance;

    for (Multiplier* multiplier : mainEngine->GetMultipliers())
    {
        relevance *= multiplier->GetValue(reaction);
        reaction->setRelevance(relevance);
        if (relevance <= 0.0f)
        {
            LogAction("Multiplier %s made reaction %s useless", multiplier->getName().c_str(),
                      reaction->getName().c_str());
            break;
        }
    }

    return relevance;
}

bool ReactionEngine::StartReaction()
{
    bool reactionExecuted = false;
    if (incomingReaction.IsValid())
    {
        // Engine::ListenAndExecute runs the listeners and the debug output, then hands the
        // action's duration to PlayerbotAI::SetActionDuration, which routes reactions back
        // to SetReactionDuration below.
        Action* const action = incomingReaction.GetAction();
        CastSourceScope const castSource(botAI, incomingReaction.GetEvent());
        {
            Pace::GoingOut const goingOut = pace.GoesOut(incomingRow);
            reactionExecuted = ListenAndExecute(action, incomingReaction.GetEvent());
        }
        if (reactionExecuted)
        {
            // a cast reaction answers for a combat table row (CF.81): traced as the combat engine traces its rows
            if (incomingReaction.IsCastReaction() && TestConstraints::CombatTraced(botAI->testConstraints))
                CombatTrace::Executed(botAI, action, action->getRelevance(), incomingReaction.Row());
            ongoingReaction = incomingReaction;
            pace.Went(incomingRow);
        }

        incomingReaction.Reset();
    }

    return reactionExecuted;
}

void ReactionEngine::StopReaction()
{
    ongoingReaction.Reset();
    aiReactionUpdateDelay = 0U;
}

bool ReactionEngine::Update(uint32 elapsed, bool minimal, bool canControlSelf, bool& reactionFound)
{
    aiReactionUpdateDelay = aiReactionUpdateDelay > elapsed ? aiReactionUpdateDelay - elapsed : 0U;

    reactionFound = false;
    bool reactionFinished = false;

    if (CanUpdateAIReaction())
    {
        if (!IsReacting())
            reactionFinished = true;
        else if (ongoingReaction.Update(elapsed))
        {
            StopReaction();
            reactionFinished = true;
        }

        if (reactionFinished)
        {
            if (HasIncomingReaction())
            {
                StartReaction();
            }
            else
            {
                // The cast reactions' one cheap test (CF.81): the bot casts or channels while its combat engine runs
                OwnCastNow const own = CastNow();
                OwnCastNow const* const casting = own.spell && botAI->GetState() == BOT_STATE_COMBAT ? &own : nullptr;
                if (PerfMonitor::IsEnabled())
                {
                    PerfMonitorScope scope(sPerfMonitor.acquire(
                        PERF_MON_TOTAL, casting ? "ReactionEngine::Find (casting)" : "ReactionEngine::Find"));
                    reactionFound = FindReaction(minimal, canControlSelf, casting);
                }
                else
                    reactionFound = FindReaction(minimal, canControlSelf, casting);
            }
        }

        if (!HasIncomingReaction() && !IsReacting())
        {
            // A look, not the skill's delay (Reaction.h). Half as often where nothing is fought and no player leads
            Player* const bot = botAI->GetBot();
            bool const calm = !bot->IsInCombat() && !bot->InBattleground() && !botAI->HasGameClientMaster();
            uint32 const reset = sPlayerbotAIConfig.ReactDelay * (calm ? 2 : 1);
            if (aiReactionUpdateDelay < reset)
                aiReactionUpdateDelay = minimal ? reset * 10 : reset;

            botAI->WakeForDue();
        }
    }

    return HasIncomingReaction() || IsReacting();
}

Action* ReactionEngine::InitializeAction(ActionNode* actionNode)
{
    Action* action = actionNode->getAction();
    if (!action)
    {
        action = aiObjectContext->GetAction(actionNode->getName());
        actionNode->setAction(action);
    }

    if (action)
    {
        action->SetReaction(true);
        // Clear any duration left over from a previous execution; the real duration is
        // applied after Execute via SetActionDuration -> SetReactionDuration.
        action->ResetDuration();
    }

    return action;
}

void ReactionEngine::SetReactionDuration(Action const* action)
{
    if (action && (IsReacting() || HasIncomingReaction()))
    {
        if (ongoingReaction.GetAction() == action)
            ongoingReaction.SetDuration(action->GetDuration());
        else if (incomingReaction.GetAction() == action)
            incomingReaction.SetDuration(action->GetDuration());
    }
}

void ReactionEngine::ResetReactions()
{
    ongoingReaction.Reset();
    incomingReaction.Reset();
    aiReactionUpdateDelay = 0U;
}

bool ReactionEngine::CanUpdateAIReaction() const
{
    // The delay is reset to reactDelay after every empty search; only search again once it
    // has fully elapsed, otherwise the trigger pass runs on every world tick.
    Player* bot = botAI->GetBot();
    return (aiReactionUpdateDelay == 0U) &&
           bot->IsInWorld() &&
           !bot->IsBeingTeleported();
}

Reaction const* ReactionEngine::GetReaction() const
{
    if (ongoingReaction.IsValid())
        return &ongoingReaction;

    if (incomingReaction.IsValid())
        return &incomingReaction;

    return nullptr;
}

ReactionEngine::OwnCastNow ReactionEngine::CastNow() const
{
    Player* const bot = botAI->GetBot();
    OwnCastNow now;
    Spell* const generic = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    if (generic && generic->getState() == SPELL_STATE_PREPARING)
        now.spell = generic;
    else if (Spell* const channel = bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
             channel && channel->getState() == SPELL_STATE_CASTING)
    {
        now.spell = channel;
        now.channel = true;
    }
    if (now.spell)
        now.leftMs = static_cast<uint32>(std::max(0, now.spell->GetCastTimeRemaining()));
    return now;
}

void ReactionEngine::ClearCastReactions()
{
    for (TriggerNode* node : castTriggers)
        delete node;
    castTriggers.clear();
    castLists.Clear();
    castAskers.clear();
    areaRows.clear();
}

// The combat engine's tables: their reaction rows (as InitReactionTriggers emits them) with each row's kind, and the
// AoE rows' spells with the kind's rule. The tables are the combat engine's own (never the context's: an alias is a
// second object under the same name, INTERFACE §6)
void ReactionEngine::BuildCastReactions()
{
    ClearCastReactions();
    castBuilt = true;
    castBuild = botAI->GetCombatEngineBuild();
    Engine* const combat = botAI->engines[BOT_STATE_COMBAT];
    if (!combat)
        return;

    for (std::string const& name : combat->GetStrategies())
    {
        SpecTableStrategy* const table = dynamic_cast<SpecTableStrategy*>(combat->GetStrategy(name));
        if (!table)
            continue;
        table->InitReactionTriggers(castTriggers);
        spec::TableView const& view = table->Table();
        for (size_t i = 0; i < view.count; ++i)
        {
            spec::Row const& row = view.rows[i];
            if (spec::IsCastReaction(row.kind))
            {
                CastSpellAction* const answer =
                    dynamic_cast<CastSpellAction*>(aiObjectContext->GetAction(std::string(row.action)));
                // an answer that is no spell (Mana Shield taken off) breaks no cast
                if (answer || row.kind != spec::Kind::Defensive)
                    castAskers.push_back(
                        {std::string(row.action),
                         row.kind == spec::Kind::Defensive ? CastBreak::Asker::Defensive : CastBreak::Asker::Interrupt,
                         answer ? aiObjectContext->GetValue<uint32>("spell id", answer->getSpell()) : nullptr});
            }
            if (row.kind != spec::Kind::Aoe)
                continue;
            CastSpellAction* const cast =
                dynamic_cast<CastSpellAction*>(aiObjectContext->GetAction(std::string(row.action)));
            if (!cast)
                continue;
            std::string const spell = cast->getSpell();
            KindRule::Rule rule = KindRule::Make(botAI, row, spell, spell);
            AreaRow area;
            area.spellId = aiObjectContext->GetValue<uint32>("spell id", spell);
            area.owned = std::move(rule.owned);
            area.holds = area.owned
                             ? area.owned.get()
                             : (rule.registered.empty() ? nullptr : aiObjectContext->GetTrigger(rule.registered));
            if (area.holds)
                areaRows.push_back(std::move(area));
        }
    }
}

ReactionEngine::CastAsker const* ReactionEngine::CastAskerOf(std::string const& action) const
{
    for (CastAsker const& entry : castAskers)
        if (entry.action == action)
            return &entry;
    return nullptr;
}

// User note 1 at the Interrupt's own target: its cast bar (a generic spell preparing) against the own cast's time left
bool ReactionEngine::InterruptBreaksNow(Action* reaction, uint32 ownLeftMs) const
{
    Unit* const enemy = reaction->GetTarget();
    if (!enemy || !enemy->IsInWorld() || !enemy->IsAlive())
        return false;
    Spell* const cast = enemy->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    if (!cast || cast->getState() != SPELL_STATE_PREPARING || cast->GetCastTime() <= 0)
        return false;

    uint32 const castMs = static_cast<uint32>(cast->GetCastTime());
    uint32 const enemyLeft = static_cast<uint32>(std::clamp(cast->GetCastTimeRemaining(), 0, cast->GetCastTime()));
    return CastBreak::InterruptBreaks(castMs, enemyLeft, ownLeftMs);
}

// The base's area rule: the channel is an AoE row's spell (any rank) and no such row's count holds
bool ReactionEngine::AreaChannelEnds(Spell const* channel) const
{
    if (!channel || !channel->GetSpellInfo())
        return false;
    uint32 const first = sSpellMgr->GetFirstSpellInChain(channel->GetSpellInfo()->Id);
    bool matched = false;
    for (AreaRow const& row : areaRows)
    {
        uint32 const id = row.spellId->Get();
        if (!id || sSpellMgr->GetFirstSpellInChain(id) != first)
            continue;
        if (row.holds->IsActive())
            return false;
        matched = true;
    }
    return CastBreak::AreaEnds(true, !matched);
}
