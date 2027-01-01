/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <list>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include "BotMotion.h"
#include "Creature.h"
#include "GossipDef.h"
#include "Log.h"
#include "NaturalTurn.h"
#include "NewRpgAction.h"
#include "NewRpgInfo.h"
#include "NewRpgInternal.h"
#include "ObjectAccessor.h"
#include "ObjectDefines.h"
#include "ObjectGuid.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "PlannerIndexViews.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "QuestDef.h"
#include "QuestExecRules.h"
#include "QuestIndex.h"
#include "QuestTalkWay.h"
#include "SharedDefines.h"
#include "Steering.h"
#include "Timer.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"
#include "WorldPacket.h"
#include "WorldSession.h"

// WT35f: the creatures a quest's objective asks the bot to talk to. The gossip is opened through the session's
// handler (CMSG_GOSSIP_HELLO), and where the credit sits on an option, the option the gather tied to the quest is
// picked through its handler (CMSG_GOSSIP_SELECT_OPTION). The log says whether it counted. Ported/adapted from
// mod-playerbots PR #2632 (head d4e5d110): its talk branch, without its direct credit call and its timers (the
// passed ring and the hold do that)
namespace
{
constexpr float QUEST_TALK_REACH_YARDS = INTERACTION_DISTANCE - 2.0f;  // within this and in sight: the hello
constexpr uint32 QUEST_FOES_LOOK_MS = IN_MILLISECONDS;                 // between looks for what an act brings out
constexpr uint32 QUEST_TALK_PAGE_MS = 2 * IN_MILLISECONDS;             // a page of a longer talk is read this long

// A quest_exec decision row (world-log.md): ref is the quest
void Trace(Player* bot, std::string_view choice, std::string_view reason, float value, uint32 questId,
           WorldLogFormat::Alternatives const& alternatives = {})
{
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, choice, reason, value, alternatives, questId);
}

// What the index holds for the objective being worked: its talk credit (TalkHow::None when it holds none), and the act
// a script credits when it is one at this creature
struct TalkWork
{
    Planner::TalkCredit talk{};
    Planner::QuestAct act{};
};

TalkWork WorkOfPlace(NewRpgInfo::DoQuest const& data)
{
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    Planner::QuestRecord const* record = index ? index->Find(data.questId) : nullptr;
    uint32 const at = Planner::QuestExec::ObjectiveOf(data.place);
    if (!record || at >= Planner::QuestExec::ObjectiveCount(*record))
        return {};
    Planner::QuestObjective const& objective = Planner::QuestExec::ObjectiveAt(*record, at);
    return {objective.talk, objective.act};
}

// The option of the talk's way that the open menu shows (QuestTalkWay.h)
std::optional<uint32> NextPage(Player* bot, ObjectGuid const& talker, Planner::TalkCredit const& talk)
{
    GossipMenu const& menu = bot->PlayerTalkClass->GetGossipMenu();
    if (menu.GetSenderGUID() != talker)
        return std::nullopt;
    return Planner::TalkWay::Next(talk.way, menu.GetMenuId(),
                                  [&menu](uint32 option) { return menu.GetItem(option) != nullptr; });
}

// What the bot sees of its talk creature. The pages turned in a talk are counted in useTries, which no other talk
// state uses (SeekTalk and ClearTarget reset it)
Planner::QuestExec::TalkSeen See(Player* bot, NewRpgInfo::DoQuest const& data, Creature* creature, TalkWork const& work)
{
    Planner::TalkCredit const& talk = work.talk;
    // An act that is no talk opens no menu
    bool const wordless = work.act.how == Planner::ActHow::Near || work.act.how == Planner::ActHow::Emote;
    Planner::QuestExec::TalkSeen seen;
    seen.select = talk.how == Planner::TalkHow::Select;
    seen.helloSent = data.held.actedAt != 0;
    seen.selected = data.held.selected;
    seen.holdOver = data.held.actedAt && GetMSTimeDiffToNow(data.held.actedAt) >= Planner::QuestActs::HoldMs(work.act);
    if (seen.helloSent && seen.select)
    {
        // The menu the hello opened: a condition (the quest taken, an item) may hide the option
        GossipMenu const& menu = bot->PlayerTalkClass->GetGossipMenu();
        seen.optionShown =
            menu.GetSenderGUID() == data.held.targetGuid && menu.GetMenuId() == talk.menu && menu.GetItem(talk.option);
        seen.wayShown = NextPage(bot, data.held.targetGuid, talk).has_value();
        seen.pages = data.held.useTries;
        seen.pageRead = GetMSTimeDiffToNow(data.held.actedAt) >= QUEST_TALK_PAGE_MS;
    }
    if (!creature || !creature->IsInWorld() || !creature->IsAlive())
        return seen;
    seen.present = true;
    seen.passed = Planner::QuestExec::Remembered(data.passed, creature->GetGUID());
    seen.usable = (wordless || (creature->GetNpcFlags() != UNIT_NPC_FLAG_NONE && !bot->IsHostileTo(creature))) &&
                  !creature->IsInCombat();
    seen.inReach = bot->GetDistance(creature) <= Planner::QuestExec::ActReach(work.act, QUEST_TALK_REACH_YARDS) &&
                   bot->IsWithinLOSInMap(creature);
    return seen;
}

// WQ6d trace: the return the core's select handler (MiscHandler.cpp HandleGossipSelectOptionOpcode) takes for this
// creature, checked in the handler's order before the packet goes: ok when it reaches the creature's script
std::string_view SelectCheck(Player* bot, ObjectGuid const& guid, uint32 option)
{
    GossipMenu const& menu = bot->PlayerTalkClass->GetGossipMenu();
    if (!menu.GetItem(option))
        return "no_item";
    if (menu.GetSenderGUID() != guid)
        return "sender";
    Creature* const creature = ObjectAccessor::GetCreatureOrPetOrVehicle(*bot, guid);
    if (!bot->GetNPCIfCanInteractWith(guid, UNIT_NPC_FLAG_NONE))
    {
        if (!creature)
            return "gone";
        if (!creature->IsAlive())
            return "dead";
        if (creature->GetCharmerGUID())
            return "charmed";
        if (creature->GetReactionTo(bot) <= REP_UNFRIENDLY)
            return "reaction";
        if (!creature->IsWithinDistInMap(bot, INTERACTION_DISTANCE))
            return "far";
        return "interact";
    }
    if (creature->GetScriptId() != creature->LastUsedScriptID)
        return "script";
    return "ok";
}

// WQ6d trace: the quest's event flag (1 set) in the bot's log, -1 when the quest is not in it
float ExploredOf(Player* bot, uint32 questId)
{
    auto const it = bot->getQuestStatusMap().find(questId);
    return it == bot->getQuestStatusMap().end() ? -1.0f : (it->second.Explored ? 1.0f : 0.0f);
}

// The client's text emote at a creature
void SendTextEmote(Player* bot, ObjectGuid const& target, uint32 textEmote)
{
    WorldPacket packet(CMSG_TEXT_EMOTE, 4 + 4 + 8);
    packet << textEmote << uint32(0) << target;
    bot->GetSession()->HandleTextEmoteOpcode(packet);
}

// The act's name in the decision rows
std::string_view WordOf(Planner::QuestAct const& act)
{
    if (act.how == Planner::ActHow::Emote)
        return "emote";
    return act.how == Planner::ActHow::Near ? "near" : "hello";
}

// Questing-4 QU25: what the bot sees of an event's beaten giver (QuestExec::BeatSeen). The restarts at this hold are
// counted in useTries, which no beat uses otherwise and ClearTarget resets with the hold
Planner::QuestExec::BeatSeen SeeBeat(Player* bot, NewRpgInfo::DoQuest const& data, Creature* creature)
{
    Planner::QuestExec::BeatSeen seen;
    seen.inCombat = bot->IsInCombat();
    seen.restarts = data.held.useTries;
    seen.settling = data.held.actedAt && GetMSTimeDiffToNow(data.held.actedAt) <
                                             std::max(Planner::QuestExec::BEAT_SETTLE_MS, WorkOfPlace(data).act.holdMs);
    if (!creature || !creature->IsInWorld() || !creature->IsAlive())
        return seen;
    seen.present = true;
    seen.passed = Planner::QuestExec::Remembered(data.passed, creature->GetGUID());
    seen.hostile = bot->IsHostileTo(creature) || creature->IsHostileTo(bot);
    seen.busy = creature->IsInCombat() || creature->IsInEvadeMode();
    seen.away = (creature->GetCreatureTemplate()->npcflag & UNIT_NPC_FLAG_QUESTGIVER) != 0 &&
                !creature->HasNpcFlag(UNIT_NPC_FLAG_QUESTGIVER);
    // A giver may fly above its arena while its scene lasts (npc_battle_at_valhalas): the bot waits below it
    seen.inReach = (bot->GetDistance(creature) <= QUEST_TALK_REACH_YARDS && bot->IsWithinLOSInMap(creature)) ||
                   (seen.away && bot->GetDistance2d(creature) <= QUEST_TALK_REACH_YARDS);
    return seen;
}
}  // namespace

void NewRpgInternal::SelectOption(Player* bot, ObjectGuid const& talker, uint32 menu, uint32 option)
{
    WorldPacket packet(CMSG_GOSSIP_SELECT_OPTION, 8 + 4 + 4);
    packet << talker << menu << option;
    bot->GetSession()->HandleGossipSelectOptionOpcode(packet);
}

bool NewRpgDoQuestAction::SeekTalk(NewRpgInfo::DoQuest& data, float maxYards)
{
    Quest const* quest = data.quest;
    int32 const slot = data.objectiveIdx;
    TalkWork const work = WorkOfPlace(data);
    Planner::TalkCredit const& talk = work.talk;
    // The objective's creature, or (WT35g) the talker of an event's chain the index names
    uint32 entry = talk.creature;
    if (!entry && quest && slot >= 0 && slot < QUEST_OBJECTIVES_COUNT && quest->RequiredNpcOrGo[slot] > 0)
        entry = static_cast<uint32>(quest->RequiredNpcOrGo[slot]);
    if (!entry)
        return false;
    // No talker is held yet: an area trigger's message (EngageTrigger) is no hello
    data.held.actedAt = 0;
    data.held.selected = false;

    float const range = std::min(maxYards, sPlayerbotAIConfig.SightDistance);
    std::list<Creature*> creatures;
    bot->GetCreatureListWithEntryInGrid(creatures, entry, range);
    Creature* nearest = nullptr;
    float nearestYards = range;
    std::shared_ptr<Planner::NodeTargets const> const nodes = Planner::Nodes();
    for (Creature* creature : creatures)
    {
        if (SkipListed(data, creature) || !OnOrder(data, creature, nodes.get()))
            continue;  // questing WQ20: one the order does not take (not of its place, off the way)
        Planner::QuestExec::TalkAct const act = Planner::QuestExec::TalkVerdict(See(bot, data, creature, work));
        // One busy (a script's phase, a fight) is waited for: the look round of the place is held while it is in sight
        if (act == Planner::QuestExec::TalkAct::NoInteract)
        {
            data.lastEngage = getMSTime();
            data.chainUse.Engaged(data.questId, Planner::QuestExec::ObjectiveOf(data.place), data.lastEngage);
        }
        if (act != Planner::QuestExec::TalkAct::Walk && act != Planner::QuestExec::TalkAct::Hello)
            continue;
        float const yards = bot->GetDistance(creature);
        if (yards < nearestYards && !LeavesCovered(creature, true))
        {
            nearest = creature;
            nearestYards = yards;
        }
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
    data.held.actedAt = 0;
    data.held.selected = false;
    data.held.useTries = 0;
    LOG_DEBUG("playerbots", "[New RPG] {} holds talk creature {} ({} yd) for quest {} objective {}", bot->GetName(),
              data.held.targetGuid.ToString(), nearestYards, data.questId, data.objectiveIdx);
    Trace(bot, "hold", "talk", nearestYards, data.questId,
          {{"entry", static_cast<float>(nearest->GetEntry())},
           {"candidates", static_cast<float>(creatures.size())},
           {"guid", static_cast<float>(data.held.targetGuid.GetCounter())}});
    return true;
}

bool NewRpgDoQuestAction::EngageTalk(NewRpgInfo::DoQuest& data)
{
    using Planner::QuestExec::TalkAct;
    // A fight holds the engagement; the combat actions fight. The walk to the creature is bounded by its stall
    // (WalkOn), the pursuit clock counts in reach only
    if (bot->IsInCombat())
        return false;
    uint32 const sinceLast = data.lastEngage ? GetMSTimeDiffToNow(data.lastEngage) : 0;
    data.lastEngage = getMSTime();
    data.chainUse.Engaged(data.questId, Planner::QuestExec::ObjectiveOf(data.place), data.lastEngage);

    Unit* unit = botAI->GetUnit(data.held.targetGuid);
    Creature* creature = unit ? unit->ToCreature() : nullptr;
    TalkWork const work = WorkOfPlace(data);
    Planner::TalkCredit const& talk = work.talk;
    Planner::QuestExec::TalkSeen seen = See(bot, data, creature, work);
    TalkAct const act = Planner::QuestExec::TalkVerdict(seen);
    bool const walks = act == TalkAct::Walk && bot->GetDistance(creature) > INTERACTION_DISTANCE;
    Planner::QuestExec::Pursue(data.held.engagedMs, data.held.ticking, false, !walks, sinceLast);
    float const entry = static_cast<float>(data.held.targetGuid.GetEntry());
    switch (act)
    {
        case TalkAct::Hold:
            // LI27h: the next page, the end of the hold, the next look for the act's foes
            if (data.held.actedAt)
            {
                botAI->Waits(data.held.actedAt, QUEST_TALK_PAGE_MS, BotEvents::Due::Act);
                botAI->Waits(data.held.actedAt, Planner::QuestActs::HoldMs(work.act), BotEvents::Due::Act);
                if (!work.act.foes.empty())
                    botAI->LookAt(BotEvents::Due::Act, QUEST_FOES_LOOK_MS);
            }
            // The act is done and its foes come: the first one there is fought, without a mark on the act's creature
            if (data.held.actedAt && !work.act.foes.empty() && GetMSTimeDiffToNow(data.lastScan) >= QUEST_FOES_LOOK_MS)
            {
                data.lastScan = getMSTime();
                bool const sought = SeekFoes(data);
                // The look may have ended the status, and data with it
                if (auto* const still = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data); sought && still)
                {
                    still->held.actedAt = 0;
                    still->held.selected = false;
                }
            }
            return true;
        case TalkAct::Done:
            if (work.act.how == Planner::ActHow::Emote && data.held.useTries + 1 < Planner::QuestActs::EMOTE_TRIES &&
                bot->GetQuestStatus(data.questId) == QUEST_STATUS_INCOMPLETE)
            {
                ++data.held.useTries;
                data.held.actedAt = 0;
                return true;
            }
            Trace(bot, "talk_done", data.held.selected ? "select" : WordOf(work.act),
                  GetMSTimeDiffToNow(data.held.actedAt) / 1000.0f, data.questId,
                  {{"entry", entry},
                   {"explored", ExploredOf(bot, data.questId)},
                   {"status", static_cast<float>(bot->GetQuestStatus(data.questId))}});
            bot->PlayerTalkClass->SendCloseGossip();
            Planner::QuestExec::Remember(data.passed, data.passedNext, data.held.targetGuid);
            ClearTarget(data);
            return true;
        case TalkAct::NoOption:
            bot->PlayerTalkClass->SendCloseGossip();
            PassOver(data, "no_option");
            return true;
        case TalkAct::Page:
        {
            uint32 const menu = bot->PlayerTalkClass->GetGossipMenu().GetMenuId();
            uint32 const option = NextPage(bot, data.held.targetGuid, talk).value_or(0);
            NewRpgInternal::SelectOption(bot, data.held.targetGuid, menu, option);
            ++data.held.useTries;
            data.held.actedAt = getMSTime();
            Trace(bot, "talk_used", "page", creature ? bot->GetDistance(creature) : 0.0f, data.questId,
                  {{"entry", entry}, {"menu", static_cast<float>(menu)}, {"option", static_cast<float>(option)}});
            return true;
        }
        case TalkAct::Select:
        {
            // WQ6d trace: the handler's return for this select, then the log's event flag right after it
            std::string_view const check = SelectCheck(bot, data.held.targetGuid, talk.option);
            float const exact = creature ? bot->GetExactDist(creature) : -1.0f;
            NewRpgInternal::SelectOption(bot, data.held.targetGuid, talk.menu, talk.option);
            data.held.selected = true;
            data.held.actedAt = getMSTime();
            Trace(bot, "talk_used", "select", creature ? bot->GetDistance(creature) : 0.0f, data.questId,
                  {{"entry", entry},
                   {"menu", static_cast<float>(talk.menu)},
                   {"option", static_cast<float>(talk.option)}});
            Trace(bot, "talk_check", check, exact, data.questId,
                  {{"guid", static_cast<float>(data.held.targetGuid.GetCounter())},
                   {"alive", creature && creature->IsInWorld() && creature->IsAlive() ? 1.0f : 0.0f},
                   {"explored", ExploredOf(bot, data.questId)}});
            return true;
        }
        case TalkAct::Skip:
        case TalkAct::NoInteract:
            // Gone or busy: not remembered, so the seek takes it again once it is back or free
            Trace(bot, "pass_over", act == TalkAct::Skip ? "gone" : "no_interact", data.held.engagedMs / 1000.0f,
                  data.questId, {{"entry", entry}});
            ClearTarget(data);
            return true;
        default:
            break;
    }
    if (Planner::QuestExec::PursuitOver(data.held.engagedMs))
    {
        PassOver(data, "clock");
        return true;
    }
    float const yards = bot->GetDistance(creature);
    if (act == TalkAct::Walk)
    {
        float const reach = Planner::QuestExec::ActReach(work.act, QUEST_TALK_REACH_YARDS);
        data.held.targetPos = WorldPosition(bot->GetMapId(), creature->GetPositionX(), creature->GetPositionY(),
                                            creature->GetPositionZ());
        // Questing-2 QS.28: within the core's own reach (the hello asks no sight) an approach that cannot end nearer
        // (a floor the mesh does not join) or ends beside it without a sight (a bird in a cage, q11460) leaves the
        // hello to that reach; farther, a failed approach passes the creature over (WalkOn)
        if (yards > INTERACTION_DISTANCE)
            return WalkOn(data, data.held.targetPos, yards, true, creature->GetEntry(), reach);
        seen.shortReach = Approach(data.held.targetGuid, reach) != ::GoTo::Answer::Going;
        if (Planner::QuestExec::TalkVerdict(seen) == TalkAct::Walk)
            return true;
    }

    // The hello as a client sends it on a click: the handler opens the gossip and runs the creature's hello script
    ResetWalk(data);
    if (bot->isMoving())
        BotMotion::Stop(botAI, *bot);
    if (!Steering::Refuses(botAI, Steering::Raw::Turn))
        botAI->Face(TurnGoal::At(creature), TurnSnapSite::Talk);
    if (work.act.how == Planner::ActHow::Emote)
        SendTextEmote(bot, data.held.targetGuid, work.act.emote);
    else if (work.act.how != Planner::ActHow::Near)
    {
        WorldPacket packet(CMSG_GOSSIP_HELLO, 8);
        packet << data.held.targetGuid;
        bot->GetSession()->HandleGossipHelloOpcode(packet);
    }
    data.held.actedAt = getMSTime();
    LOG_DEBUG("playerbots", "[New RPG] {} talks to {} for quest {}", bot->GetName(), creature->GetEntry(),
              data.questId);
    Trace(bot, "talk_used", WordOf(work.act), yards, data.questId,
          {{"entry", entry}, {"guid", static_cast<float>(data.held.targetGuid.GetCounter())}});
    return true;
}

bool NewRpgDoQuestAction::SeekBeat(NewRpgInfo::DoQuest& data, float maxYards)
{
    uint32 const entry = WorkOfPlace(data).talk.creature;
    if (!entry)
        return false;
    float const range = std::min(maxYards, sPlayerbotAIConfig.SightDistance);
    std::list<Creature*> creatures;
    bot->GetCreatureListWithEntryInGrid(creatures, entry, range);
    Creature* nearest = nullptr;
    float nearestYards = range;
    std::shared_ptr<Planner::NodeTargets const> const nodes = Planner::Nodes();
    for (Creature* creature : creatures)
    {
        if (SkipListed(data, creature) || !OnOrder(data, creature, nodes.get()) ||
            Planner::QuestExec::BeatVerdict(SeeBeat(bot, data, creature)) == Planner::QuestExec::BeatAct::Skip)
            continue;
        float const yards = bot->GetDistance(creature);
        if (yards < nearestYards && !LeavesCovered(creature))
        {
            nearest = creature;
            nearestYards = yards;
        }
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
    data.held.useTries = 0;
    data.held.actedAt = getMSTime();
    Trace(bot, "hold", "beat", nearestYards, data.questId,
          {{"entry", static_cast<float>(nearest->GetEntry())},
           {"guid", static_cast<float>(data.held.targetGuid.GetCounter())}});
    return true;
}

bool NewRpgDoQuestAction::EngageBeat(NewRpgInfo::DoQuest& data)
{
    using Planner::QuestExec::BeatAct;
    // The fight the take started holds the engagement; the combat actions fight it (the giver is a hostile attacker
    // until it evades) and the pursuit clock holds
    if (bot->IsInCombat())
    {
        data.held.actedAt = getMSTime();  // the script's answer to the fight counts from its end
        return false;
    }
    uint32 const sinceLast = data.lastEngage ? GetMSTimeDiffToNow(data.lastEngage) : 0;
    data.lastEngage = getMSTime();

    Unit* unit = botAI->GetUnit(data.held.targetGuid);
    Creature* creature = unit ? unit->ToCreature() : nullptr;
    Planner::QuestExec::BeatSeen const seen = SeeBeat(bot, data, creature);
    BeatAct const act = Planner::QuestExec::BeatVerdict(seen);
    Planner::QuestExec::Pursue(data.held.engagedMs, data.held.ticking, false, act != BeatAct::Walk, sinceLast);
    float const entry = static_cast<float>(data.held.targetGuid.GetEntry());
    if (act == BeatAct::Skip)
    {
        Trace(bot, "pass_over", "gone", data.held.engagedMs / 1000.0f, data.questId, {{"entry", entry}});
        ClearTarget(data);
        return true;
    }
    if (act == BeatAct::PassOver)
    {
        PassOver(data, "restarts");
        return true;
    }
    // Its tries bound the take, which a long wait at the giver leaves its turn
    if (act != BeatAct::Restart &&
        Planner::QuestExec::PursuitOver(data.held.engagedMs,
                                        seen.away ? Planner::QuestExec::BEAT_AWAY_MS : Planner::QuestExec::PURSUIT_MS))
    {
        PassOver(data, "clock");
        return true;
    }
    if (act == BeatAct::Hold)
        return true;
    float const yards = bot->GetDistance(creature);
    if (act == BeatAct::Walk)
    {
        data.held.targetPos = WorldPosition(bot->GetMapId(), creature->GetPositionX(), creature->GetPositionY(),
                                            creature->GetPositionZ());
        return WalkOn(data, data.held.targetPos, yards, true, creature->GetEntry(), QUEST_TALK_REACH_YARDS);
    }

    // Friendly and idle in reach: the quest taken again, which turns the giver on the bot (QU.10)
    ResetWalk(data);
    if (bot->isMoving())
        BotMotion::Stop(botAI, *bot);
    if (!Steering::Refuses(botAI, Steering::Raw::Turn))
        botAI->Face(TurnGoal::At(creature), TurnSnapSite::Talk);
    Quest const* quest = sObjectMgr->GetQuestTemplate(data.questId);
    char const* const refusal = quest ? RestartRefusal(quest, data.held.targetGuid) : nullptr;
    bool const taken = quest && !refusal && RestartQuest(quest, data.held.targetGuid);
    ++data.held.useTries;
    data.held.actedAt = getMSTime();
    bool const held = bot->GetQuestStatus(data.questId) != QUEST_STATUS_NONE;
    Trace(bot, "beat", taken ? "restart" : (!held ? "lost" : (refusal ? refusal : "refused")), yards, data.questId,
          {{"entry", entry}, {"restarts", static_cast<float>(data.held.useTries)}});
    return true;
}

char const* NewRpgBaseAction::RestartRefusal(Quest const* quest, ObjectGuid giver)
{
    uint32 const questId = quest->GetQuestId();
    if (bot->FindQuestSlot(questId) >= bot->GetQuestLogSize())
        return "refused:log";
    // The take's own checks (the giver offers it, the bot may talk to it, Player::CanTakeQuest but its status check,
    // which the held quest fails), asked before the drop, so a take the game would refuse never empties the slot: the
    // next quest of the chain already done refuses it too (SatisfyQuestNextChain; QU25's first live run). A timed
    // quest skips the one-at-a-time check, which its own running clock fails (WQC1). No give-up: QuestLogRules'
    // Abandon is untouched, and the stats count no drop
    Creature* const creature = bot->GetNPCIfCanInteractWith(giver, UNIT_NPC_FLAG_QUESTGIVER);
    if (!creature || !creature->hasQuest(questId))
        return "refused:giver";
    if (!bot->SatisfyQuestClass(quest, false) || !bot->SatisfyQuestRace(quest, false) ||
        !bot->SatisfyQuestLevel(quest, false) || !bot->SatisfyQuestSkill(quest, false) ||
        !bot->SatisfyQuestReputation(quest, false))
        return "refused:bot";
    if (!bot->SatisfyQuestExclusiveGroup(quest, false))
        return "refused:group";
    if (!bot->SatisfyQuestPreviousQuest(quest, false) || !bot->SatisfyQuestPrevChain(quest, false) ||
        !bot->SatisfyQuestBreadcrumb(quest, false))
        return "refused:earlier";
    if (!bot->SatisfyQuestNextChain(quest, false))
        return "refused:later";
    if (!bot->SatisfyQuestDay(quest, false) || !bot->SatisfyQuestWeek(quest, false) ||
        !bot->SatisfyQuestMonth(quest, false) || !bot->SatisfyQuestSeasonal(quest, false))
        return "refused:time";
    return bot->SatisfyQuestConditions(quest, false) ? nullptr : "refused:conditions";
}
