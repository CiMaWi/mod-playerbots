/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Camp groups in the quest executor (groups-guilds WS.40-WS.42): the sight trigger's camp moments, a party stop's
// mates and the step to them, and awareness's judgement of a target with the danger entry it writes. Split from
// NewRpgQuestExec.cpp

#include "NewRpgQuestCamp.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <ctime>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

#include "Awareness.h"
#include "AwarenessRules.h"
#include "BotMotion.h"
#include "BotTravel.h"
#include "Creature.h"
#include "EliteQuestRules.h"
#include "EventLog.h"
#include "GoalInterface.h"
#include "Group.h"
#include "HeldTrip.h"
#include "ItemBotFacts.h"
#include "NewRpgAction.h"
#include "NewRpgInfo.h"
#include "NewRpgSoughtTarget.h"
#include "NewRpgStatusEnd.h"
#include "ObjectAccessor.h"
#include "PerfMonitor.h"
#include "PlannerBotState.h"
#include "PlannerIndexViews.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "QuestExecRules.h"
#include "QuestGroupBoard.h"
#include "QuestGroupConfig.h"
#include "QuestGroupRules.h"
#include "QuestTakeRules.h"
#include "ReachRule.h"
#include "TestConstraints.h"
#include "ThreatManager.h"
#include "Timer.h"
#include "UpkeepRules.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"

using NewRpgInternal::AskBotsSeen;
using NewRpgInternal::QUEST_SCAN_YARDS;

namespace
{
// A quest_exec decision row (world-log.md): ref is the quest
void Trace(Player* bot, std::string_view choice, std::string_view reason, float value, uint32 questId,
           WorldLogFormat::Alternatives const& alternatives = {})
{
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, choice, reason, value, alternatives, questId);
    // A transition of the executor: its next step in the same check when this one took no time (questing WQ55)
    if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot))
        botAI->ChainOn();
}

// Groups-guilds WS18e (WS.50): a mate present by the members' views, within the bot's reach (ReachRule::
// InReach; its callers look at mates near the bot or the spot), alive and not in an interlude
bool Present(Player* bot, Player* member)
{
    return member && member != bot && ReachRule::InReach(bot, member) && member->IsAlive() &&
           !QuestGroupBoard::InInterlude(member);
}

// Groups-guilds WS18h (plan 3.12 point 5): a mate rests: out of combat and not full, below LowHealth or MediumMana or
// seated with a regen aura (Upkeep::RestGoesOn; the seat as BridgeBotState reads it). Read on the mate's map thread,
// which is the bot's (Present)
bool Rests(Player* mate)
{
    if (mate->IsInCombat())
        return false;
    float const mana = mate->GetMaxPower(POWER_MANA) ? mate->GetPowerPct(POWER_MANA) : -1.0f;
    bool const seated = mate->IsSitState() &&
                        (mate->HasAuraType(SPELL_AURA_MOD_REGEN) || mate->HasAuraType(SPELL_AURA_MOD_POWER_REGEN));
    return Upkeep::RestGoesOn(seated, mate->GetHealthPct(), mana, !mate->IsAlive(),
                              static_cast<float>(sPlayerbotAIConfig.LowHealth),
                              static_cast<float>(sPlayerbotAIConfig.MediumMana));
}

// Questing-2 QS16a: awareness's `decision target left <reason>` row, at most once per creature and minute (rows: the
// last row's time per creature), as the grind writes it (GrindTargetValue::Takes)
void NoteLeftRow(Player* bot, std::unordered_map<uint64, std::time_t>& rows, Creature* creature,
                 AwarenessRules::TargetAnswer const& answer)
{
    uint64 const guid = creature->GetGUID().GetRawValue();
    std::time_t const now = GetEpochTime().count();
    auto const last = rows.find(guid);
    if (!AwarenessRules::RowDue(last == rows.end() ? 0 : static_cast<std::int64_t>(last->second), now))
        return;
    std::erase_if(rows, [now](auto const& row) { return AwarenessRules::RowDue(row.second, now); });
    rows[guid] = now;
    // Awareness AT2a: what the watcher's sentence needs: ref the target's entry, ours, the other enemies, and the first
    // joiners as `<clause>` <entry>
    WorldLogFormat::Alternatives alternatives{{"ours", static_cast<float>(answer.ours) / 1000.0f},
                                              {"others", static_cast<float>(answer.others)}};
    // Awareness-supervised AV7b: it can be pulled out of them, to be fought there
    if (answer.planned)
    {
        alternatives.Add({"stand_x", answer.points.standX});
        alternatives.Add({"stand_y", answer.points.standY});
    }
    for (AwarenessRules::Joiner const& joiner : answer.named)
        if (joiner.clause != AwarenessRules::JoinClause::None)
            alternatives.Add({AwarenessRules::Word(joiner.clause), static_cast<float>(joiner.entry)});
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Target, "left", AwarenessRules::Word(answer.reason),
                       static_cast<float>(answer.weight) / 1000.0f, alternatives, creature->GetEntry());
}
}  // namespace

namespace NewRpgInternal
{
// Groups and guilds WS18d (WS.58, WS.63), the sight trigger at the executor's camp moments (WS16d-2's, kept as
// moments): the lone bot on a field order passes over a target another tapped (cause Tap; the tapper a candidate, in
// sight or not) or awareness left (cause Left) and asks the best fit of the players it sees within AskYards
// (QuestGroupBoard::AskBotsSeen). One look a QUEST_SCAN_MS at most (`lookMs`), so a pack judged creature by creature
// asks once
void AskBotsSeen(PlayerbotAI* botAI, Player* bot, Player* tapper, QuestGroupBoard::Trigger cause, uint32& lookMs)
{
    uint32 const now = getMSTime();
    if ((lookMs && getMSTimeDiff(lookMs, now) < QUEST_SCAN_MS) || bot->GetGroup() || !QuestGroupBoard::MayForm(botAI))
        return;
    lookMs = now ? now : 1;
    QuestGroupBoard::Instance().AskBotsSeen(bot, cause, nullptr, tapper);
}

// Groups and guilds WS19f (WS.74): a lone bot working a field order has no planner moment for minutes, so a group that
// comes into sight meanwhile was never asked (lab31 w8). Its scan that holds nothing looks too, cause Sight, at most
// every SightSeconds (QuestGroupRules::SightDue): the cheap gates and the stamp first, then the board's look (its
// gates, the AI's "nearest friendly players", the ask that builds the bot's inputs only when it is taken). A look that
// saw a player within AskYards and asked nobody writes `decision:qgroup unasked`, reason the gate that refused (once
// a look; `pair` writes nothing: that pair's ask or refusal has its rows)
void SightLook(PlayerbotAI* botAI, Player* bot, uint32& lookMs)
{
    uint32 const now = getMSTime();
    if (bot->GetGroup() || !QuestGroupBoard::MayForm(botAI) ||
        !Planner::QuestGroupRules::SightDue(lookMs, getMSTimeDiff(lookMs, now), QuestGroupConfigStorage().SightSeconds))
        return;
    lookMs = now ? now : 1;
    PerfMonitorScope const row(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "planner qgroup sight")
                                                        : nullptr);
    std::string_view gate;
    if (!QuestGroupBoard::Instance().AskBotsSeen(bot, QuestGroupBoard::Trigger::Sight, nullptr, nullptr, &gate) &&
        !gate.empty() && gate != "reach" && gate != "pair")
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QGroup, "unasked", gate, 0.0f, {}, 0);
}

// Planner-3 PV7 (PV.2), the spawn trigger: the bot waits at its empty node for its target's respawn
// (QuestFieldExec::AwaitsRespawn), and a bot within SPAWN_YARDS of it waits there too for a creature kind its order
// seeks: the two would compete for the one spawn, as a party both are credited by its kill. Its own owner beside the
// sight trigger (WS18d): the partner is the nearest such waiter, not the best fit in sight. One search a look at most
// (`lookMs`, the scan's QUEST_SCAN_MS); the board's Ask holds the free test, the interlude refusal and the pair limit
void SpawnTrigger(PlayerbotAI* botAI, Player* bot, Planner::QuestOrderRun const& run, uint32& lookMs)
{
    uint32 const now = getMSTime();
    if ((lookMs && getMSTimeDiff(lookMs, now) < QUEST_SCAN_MS) || !QuestGroupBoard::MayForm(botAI))
        return;
    lookMs = now ? now : 1;
    auto const waitsWith = [&run](Player* other)
    {
        PlayerbotAI* const ai = GET_PLAYERBOT_AI(other);
        auto const* doing = ai ? std::get_if<NewRpgInfo::DoQuest>(&ai->rpgInfo.data) : nullptr;
        if (!doing || !Planner::QuestFieldExec::AwaitsRespawn(doing->order))
            return false;
        for (Planner::QuestOrderSeek const& theirs : doing->order.seeks)
            for (Planner::QuestOrderSeek const& ours : run.seeks)
                if (!theirs.object && !ours.object && theirs.entry == ours.entry)
                    return true;
        return false;
    };
    Player* partner = nullptr;
    float nearest = SPAWN_YARDS;
    for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("nearest friendly players")->Get())
    {
        Player* const other = ObjectAccessor::GetPlayer(*bot, guid);
        if (!other || other == bot || !other->IsInWorld() || other->GetMap() != bot->GetMap())
            continue;
        float const yards = bot->GetDistance(other);
        if (yards <= nearest && waitsWith(other))
        {
            partner = other;
            nearest = yards;
        }
    }
    if (partner)
        QuestGroupBoard::Instance().AskSpawnMate(bot, partner);
}

// Groups-guilds WS17f (WS.49): `QuestGroup spot` (id the stop's node; amount 0 set, 1 moved, WS19a 2 dead: moved on
// from a node with nothing left to another node of the place) and `quest_exec spot` (reason set, move or dead, value
// the member's yards to the spot, alternatives the spot's x, y and node: the stop's, for dead the place's node it went
// to) by the member that set or moved it, outside the board's lock
enum class SpotHow : uint8
{
    Set = 0,
    Move = 1,
    Dead = 2
};

void NoteSpot(Player* bot, uint32 node, SpotHow how, float x, float y, uint32 questId, uint32 to = 0)
{
    EventLog::Emit(bot, EventLog::EventType::QuestGroup, "spot", node, static_cast<uint8>(how));
    char const* const reason = how == SpotHow::Dead ? "dead" : (how == SpotHow::Move ? "move" : "set");
    Trace(bot, "spot", reason, bot->GetExactDist2d(x, y), questId,
          {{"x", x}, {"y", y}, {"node", static_cast<float>(how == SpotHow::Dead ? to : node)}});
}

// Groups-guilds WS17f (WS.50): at a party stop a member begins no fight until the members with it (present, within
// helpYards of the member itself, as awareness counts a fight's helpers, or of a busy spot, QuestGroupRules::
// WithParty; the member always) hold together against the
// stop's foes (QuestGroupRules::PartyReady): the node's danger entry in the member's memory and the strongest target of
// an elite or group quest it works there (a foe it knows: none, no wait). The step is QuestGroupRules::PartyStepOf
// (round 10): a ready party takes, a member not with one walks to the spot (`there` false) or waits there, and says
// so once a wait (`quest_exec wait_party`, reason `wait` when its clock starts, `away` when the wait lasted WaitSeconds
// and the board marked the missing away; value the members missing, alternatives those with it, the node and the
// spot's x, y). The member's map thread: the group's members within its reach are read there; one beyond it on the map
// is missing unless the board has it away (QuestGroupRules::PartyMateOf)
// WS20e2: the order's first take there says why (`quest_exec party_take`, QuestGroupRules::PartyTakeOf: reason
// `unnamed`, `alone` or `ready`; value the members with it, itself included; alternatives the node and the spot's x, y)
Planner::QuestGroupRules::PartyStep PartyStepAt(Player* bot, Planner::QuestOrderRun& run, float spotX, float spotY,
                                                bool waiting, bool there, bool spotBusy, uint32 questId)
{
    using Planner::QuestGroupRules::PartyMate;
    using Planner::QuestGroupRules::PartyStep;
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    Group* const group = bot->GetGroup();
    if (!botAI || !group)
        return PartyStep::Take;
    auto const mateOf = [bot](Player* member)
    {
        bool const onMap = member->IsInWorld() && member->FindMap() == bot->FindMap();
        bool const inReach = ReachRule::InReach(bot, member);
        bool const away = inReach ? !member->IsAlive() || QuestGroupBoard::InInterlude(member)
                                  : onMap && QuestGroupBoard::Instance().IsAway(member->GetGUID().GetRawValue());
        return Planner::QuestGroupRules::PartyMateOf(onMap, inReach, away);
    };
    float const help = AwarenessRules::STRENGTH.helpYards;
    std::vector<Planner::EliteQuest::Fighter> atSpot;
    std::vector<uint64> missing;
    Planner::EliteQuest::Fighter self{};
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* const member = ref->GetSource();
        if (!member)
            continue;
        PartyMate const mate = member == bot ? PartyMate::Read : mateOf(member);
        if (mate == PartyMate::Out)
            continue;  // on another map, dead or in an interlude: away by the members' views, not missing here
        if (member != bot && (mate == PartyMate::Missing ||
                              !Planner::QuestGroupRules::WithParty(
                                  member->GetExactDist2d(bot), member->GetExactDist2d(spotX, spotY), spotBusy, help)))
        {
            missing.push_back(member->GetGUID().GetRawValue());
            continue;
        }
        PlayerbotAI* const memberAI = GET_PLAYERBOT_AI(member);
        atSpot.push_back({memberAI ? Awareness::WorthHundredths(memberAI) : 0,
                          static_cast<uint8>(std::clamp(std::lround(member->GetHealthPct()), 0L, 100L)),
                          static_cast<uint8>(member->GetLevel())});
        if (member == bot)
            self = atSpot.back();
    }
    Planner::QuestGroupRules::PartyFoe foe;
    if (std::optional<Planner::DangerNode> const danger = Planner::DangerNow(botAI, run.order.node))
        foe.danger = *danger;
    if (std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests())
        for (Planner::QuestOrderNeed const& need : run.order.expected)
        {
            Planner::QuestRecord const* const quest =
                need.objective != Planner::ORDER_HAND_IN && need.objective != Planner::ORDER_TAKE
                    ? index->Find(need.quest)
                    : nullptr;
            if (!quest || !(quest->flags & Planner::Take::GROUP_FLAGS) ||
                (quest->flags & Planner::EliteQuest::NEVER_FLAGS))
                continue;
            Planner::EliteQuest::Foe const of = Planner::EliteQuest::FoeOf(*quest);
            if (!foe.elite || Planner::EliteQuest::Stronger(of, *foe.elite))
                foe.elite = of;
        }
    uint64 const guid = bot->GetGUID().GetRawValue();
    // A party stop whose foe the member's own memory does not name (the group's plan joined another member's danger
    // entry, GroupRoute's JoinMemory) has nothing to weigh those at the spot against: no wait, the member's judgement
    // of each target (awareness, which counts the helpers near) decides its fights as at any stop
    bool const ready = !(foe.danger || foe.elite) || Planner::QuestGroupRules::PartyReady(atSpot, foe);
    PartyStep const step = Planner::QuestGroupRules::PartyStepOf(ready, there);
    if (step != PartyStep::Wait)
    {
        if (ready && waiting)
            QuestGroupBoard::Instance().NotePartyReady(guid);
        if (step == PartyStep::Take && !run.partyTaken)
        {
            run.partyTaken = true;
            Trace(bot, "party_take",
                  Planner::QuestGroupRules::PartyTakeWord(Planner::QuestGroupRules::PartyTakeOf(self, foe)),
                  static_cast<float>(atSpot.size()), questId,
                  {{"node", static_cast<float>(run.order.node)}, {"x", spotX}, {"y", spotY}});
        }
        return step;
    }
    QuestGroupBoard::PartyWait const wait = QuestGroupBoard::Instance().NotePartyWait(guid, run.order.node, missing);
    if (wait.begun || wait.over)
        Trace(bot, "wait_party", wait.over ? "away" : "wait", static_cast<float>(missing.size()), questId,
              {{"at", static_cast<float>(atSpot.size())},
               {"node", static_cast<float>(run.order.node)},
               {"x", spotX},
               {"y", spotY}});
    return step;
}

std::optional<Planner::QuestFieldExec::SpotChoice> AskSpot(Player* bot, Planner::QuestOrderRun& run,
                                                           std::vector<Planner::QuestFieldExec::Candidate>& candidates,
                                                           uint32 questId, bool moveOn)
{
    // WS19a (WS.71): the spot belongs to a field order at a node's point (HasPoint). A hand-in or take order with kills
    // on its way keeps its own aim and its own picks (WS19a run 3: the spot as a hand-in order's place held every
    // member at the idle spot, never arrived, until the order's walk bound; with the spot's answer only as its place's
    // gate, Walk still turned a member with a kill beyond helpYards back to the idle spot)
    // Pathing-2 PB16a: the spot lies on the order's map; elsewhere the order's own trip goes on
    if (!run.order.node || run.order.mapId != bot->GetMapId() || !bot->GetGroup() ||
        !Planner::QuestFieldExec::HasPoint(run))
        return std::nullopt;
    float const x = bot->GetPositionX();
    float const y = bot->GetPositionY();
    // WS17f (WS.49): the spot is every member's wait place at the stop. A member asks it from its order's first look,
    // arrived or on its way (round 6: members of a spread stop took and killed on their way and never arrived, so no
    // spot was set and their fights stood anywhere). The first look that sees a target of the stop sets it at the
    // member's aim (its drawn wait place, else where it stands; at a party stop where it stands, FirstSpotAim), and a
    // member's wait place follows the spot, so the order's own walk and the walk to the spot have one aim (run 1: 125
    // yd apart)
    bool const drawn = run.waitSpot && run.waitSpot != GROUP_SPOT_PLACE;
    Planner::QuestGroupRules::SpotAim const aim = Planner::QuestGroupRules::FirstSpotAim(
        run.order.party, drawn, run.waitX, run.waitY, run.waitZ, x, y, bot->GetPositionZ());
    QuestGroupBoard::SpotView const view = QuestGroupBoard::Instance().ReadSpot(
        bot->GetGUID().GetRawValue(), run.order.node, aim.x, aim.y, aim.z, x, y, !candidates.empty());
    if (!view.on)
        return std::nullopt;
    // Round 10: the spot's own height (run 9: a height read from the member's own put it 10 yd under the ground)
    if (run.waitSpot != GROUP_SPOT_PLACE || std::hypot(run.waitX - view.x, run.waitY - view.y) > 1.0f)
        Planner::QuestFieldExec::TakePlace(run, GROUP_SPOT_PLACE, view.x, view.y, view.z);
    if (view.set)
        NoteSpot(bot, run.order.node, SpotHow::Set, view.x, view.y, questId);
    Planner::QuestFieldExec::Spot spot;
    spot.set = true;
    spot.node = run.order.node;
    spot.x = view.x;
    spot.y = view.y;
    float const help = AwarenessRules::STRENGTH.helpYards;
    Planner::QuestFieldExec::SpotChoice choice =
        Planner::QuestFieldExec::SpotAnswer(candidates, spot, x, y, view.idle, help);
    using Planner::QuestFieldExec::SpotWord;
    // WS19a (WS.71): a look with nothing at all, the member at the group's idle spot: the spot moves on to the next
    // node of the place, or the group waits (EmptyLookAt over the place, on the board under its lock, so two members do
    // not move it twice). PK1: every node of the place in this look is empty, for the group and in the member's memory
    if (moveOn && choice.word == SpotWord::Stay && candidates.empty() && view.idle &&
        std::hypot(x - view.x, y - view.y) <= help)
    {
        uint64 const guid = bot->GetGUID().GetRawValue();
        QuestGroupBoard& board = QuestGroupBoard::Instance();
        std::vector<Planner::QuestFieldExec::EmptyNote> const seen = Planner::EmptyInSight(
            bot, run, view.at, board.PublishPlace(guid, run.order.node, view.at, Planner::StopPlace(bot, run)));
        Planner::QuestFieldExec::SpotChoice const on = board.MoveSpotOn(guid, run.order.node, view.at, seen, x, y);
        if (on.word == SpotWord::Next || on.word == SpotWord::Wait)
            Planner::RememberEmpty(GET_PLAYERBOT_AI(bot), run.order, view.at, seen);
        if (on.word == SpotWord::Next)
        {
            Planner::QuestFieldExec::TakePlace(run, GROUP_SPOT_PLACE, on.x, on.y, on.z);
            NoteSpot(bot, run.order.node, SpotHow::Dead, on.x, on.y, questId, on.node);
        }
        return on.word == SpotWord::Next || on.word == SpotWord::Wait ? on : choice;
    }
    // WS17f (WS.50): a take at a party stop waits for a party that holds together with the member (PartyStepAt): a
    // member not with one walks to the spot (its wait begins there), one there stands until the party holds (the look's
    // candidates stay a find, so the stop is not dry). WS18e-b: a party stop by the plan's mark or by the node's danger
    // entry in the member's memory (QuestGroupRules::PartyStop)
    if (choice.word != SpotWord::Take && choice.word != SpotWord::Move)
        return choice;
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    bool const dangerKnown = botAI && Planner::DangerNow(botAI, run.order.node);
    if (Planner::QuestGroupRules::PartyStop(run.order.party, dangerKnown))
    {
        bool const there = bot->GetExactDist2d(view.x, view.y) <= help;
        Planner::QuestGroupRules::PartyStep const step =
            PartyStepAt(bot, run, view.x, view.y, view.waiting, there, !view.idle, questId);
        if (step != Planner::QuestGroupRules::PartyStep::Take)
        {
            choice.word = step == Planner::QuestGroupRules::PartyStep::Wait ? SpotWord::Stay : SpotWord::Walk;
            choice.x = view.x;
            choice.y = view.y;
        }
    }
    // WS18h (plan 3.12 point 5): the rest hold. A take at the group's stop, out of combat, waits while a present mate
    // within helpYards rests (Rests), at most WaitSeconds a wait (QuestGroupRules::RestStepOf on the member's board
    // row), and says so once a wait (`quest_exec wait_rest`, reason `wait` when its clock starts, `over` when it ran
    // out; value the mates resting, the node in the alternatives). An assist (a mate already fights) and the combat
    // engine's own fights come before the look; the candidates stay a find, as the party wait's
    if ((choice.word == SpotWord::Take || choice.word == SpotWord::Move) && !bot->IsInCombat())
    {
        uint32 resting = 0;
        if (Group* const group = bot->GetGroup())
            for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
            {
                Player* const mate = ref->GetSource();
                if (Present(bot, mate) && mate->GetExactDist2d(bot) <= help && Rests(mate))
                    ++resting;
            }
        QuestGroupBoard::RestHold const rest =
            QuestGroupBoard::Instance().NoteRestWait(bot->GetGUID().GetRawValue(), run.order.node, resting != 0);
        if (rest.begun || rest.over)
            Trace(bot, "wait_rest", rest.over ? "over" : "wait", static_cast<float>(resting), questId,
                  {{"node", static_cast<float>(run.order.node)}});
        if (rest.hold)
        {
            // Item use WI21d: the hold is where a member places a feast or a ritual for the group (ItemUse::PlaceFor)
            if (PlayerbotAI* const holdAI = GET_PLAYERBOT_AI(bot))
                ItemUse::NoteGroupHold(holdAI);
            choice.word = SpotWord::Stay;
            choice.x = view.x;
            choice.y = view.y;
        }
    }
    return choice;
}

void MoveSpot(Player* bot, Planner::QuestOrderRun const& run, float x, float y, float z, uint32 questId)
{
    if (QuestGroupBoard::Instance().MoveSpot(bot->GetGUID().GetRawValue(), run.order.node, x, y, z))
        NoteSpot(bot, run.order.node, SpotHow::Move, x, y, questId);
}
}  // namespace NewRpgInternal

bool NewRpgDoQuestAction::StepToSpot(NewRpgInfo::DoQuest& data)
{
    Planner::QuestOrderRun& run = data.order;
    // Pathing-2 PB16a: on another map than the order's (the tram's) no spot answer holds the member or ends its trip
    if (!run.spotWord || run.spotNode != run.order.node || run.order.mapId != bot->GetMapId())
        return false;
    using Planner::QuestFieldExec::SpotWord;
    auto const word = static_cast<SpotWord>(run.spotWord - 1);
    if (word != SpotWord::Stay && word != SpotWord::Walk)
        return false;
    float const reach = AwarenessRules::STRENGTH.helpYards / 2.0f;
    // WS17f round 9 (SpotEndsTrip): the answer holds the member, so the order's own trip to elsewhere ends here; its
    // end is read at once, so no later walk of the order takes it for its own
    BotTravel& travel = botAI->GetTravel();
    HeldTrip const* const trip = travel.Trip();
    bool const tripHeld = trip && travel.TripHolder() == static_cast<uint32>(botAI->rpgInfo.GetStatus());
    // GR26a: only a trip that is a walk to the spot goes on by nearing it; any other ends unless it ends at the spot
    bool const toSpot = tripHeld && trip->dest == data.spotWalk && trip->dest.GetMapId() == bot->GetMapId();
    float const memberToSpot = toSpot ? bot->GetExactDist2d(run.spotX, run.spotY) : 0.0f;
    bool const tripEnds = Planner::QuestFieldExec::SpotEndsTrip(
        word, tripHeld, tripHeld ? trip->dest.GetExactDist2d(run.spotX, run.spotY) : 0.0f, memberToSpot,
        toSpot ? bot->GetExactDist2d(trip->dest.GetPositionX(), trip->dest.GetPositionY()) : 0.0f, reach);
    if (tripEnds)
    {
        // an interrupted trip's row names who dropped it (AbortTrip): `trip abort spot`, Travel abort:interrupted
        RpgStatus::TripEnded(botAI, StatusEnd::Outcome::Interrupted,
                             {.word = "spot", .text = "the group's spot holds the member"});
        RpgStatus::TakeTripEnd(botAI);
    }
    // Another member is busy at the spot and nothing is in reach of it, or the party is not there yet: the member
    // stands until its next look; a walk of the order under way stops (its local piece would carry it on)
    if (word == SpotWord::Stay)
    {
        if (tripEnds || data.walkDest != WorldPosition())
        {
            ResetWalk(data);
            if (bot->isMoving())
                BotMotion::Stop(botAI, *bot);
        }
        return true;
    }
    if (tripEnds)
        ResetWalk(data);
    if (bot->GetExactDist2d(run.spotX, run.spotY) <= reach)
    {
        run.spotWord = 0;  // there: the next look answers anew
        return false;
    }
    // WS19a (WS.71): a member on its way to the group's spot is not quiet: the spot is where the group works, and a
    // spot moved on to the place's next node may stand a longer walk off than the look time (WS19a run 2: the quick
    // quiet ended the order dry on a 195 yd walk, and with it the group's stop). The quiet counts from the arrival
    Planner::QuestFieldExec::NoteWait(data.order, Planner::OrderWaitKind::Group, getMSTime());
    // One aim per spot: the walk is begun once (one `to_spot` row), not anew each tick
    bool const walking =
        data.walkDest != WorldPosition() && !data.walkToTarget && data.walkDest == data.spotWalk &&
        data.walkDest.GetMapId() == bot->GetMapId() &&
        Planner::QuestFieldExec::SpotWalkServes(
            data.walkDest.GetExactDist2d(run.spotX, run.spotY), bot->GetExactDist2d(run.spotX, run.spotY),
            bot->GetExactDist2d(data.walkDest.GetPositionX(), data.walkDest.GetPositionY()), reach);
    WorldPosition dest = data.walkDest;
    if (!walking)
    {
        // round 10: the spot's own height, which AskSpot put on the run's group place (run 9: a height read from the
        // member's own put the spot 10 yd under the ground and the walk was refused, `fragment:none`)
        bool const placed = run.waitSpot == NewRpgInternal::GROUP_SPOT_PLACE &&
                            std::hypot(run.waitX - run.spotX, run.waitY - run.spotY) <= 1.0f;
        float const ground =
            placed ? run.waitZ : BotMotion::StandHeight(*bot, run.spotX, run.spotY, bot->GetPositionZ());
        dest = WorldPosition(run.order.mapId, run.spotX, run.spotY,
                             ground > INVALID_HEIGHT ? ground : bot->GetPositionZ());
        Trace(bot, "to_spot", run.order.party ? "party" : "group", bot->GetExactDist2d(run.spotX, run.spotY),
              data.questId, {{"x", run.spotX}, {"y", run.spotY}, {"node", static_cast<float>(run.order.node)}});
        data.spotWalk = dest;
    }
    return WalkOn(data, dest, bot->GetDistance(dest), false, 0, reach);
}

Planner::TargetJudgement NewRpgDoQuestAction::Judge(NewRpgInfo::DoQuest& data, Creature* creature)
{
    judgedJoins = 0;
    // Questing-2 QS28: nor is a critter nobody fights, which cannot fight back (awareness's picture leaves it out, so
    // its answer would be unknown and the critter of a quest never held). The same for a trigger and an unattackable
    // unit, which a quest's item, spell or talk is meant for
    if (bot->IsFriendlyTo(creature) || (creature->IsCritter() && !creature->IsInCombat()) || creature->IsTrigger() ||
        creature->HasUnitFlag(UNIT_FLAG_NON_ATTACKABLE) || creature->HasUnitFlag(UNIT_FLAG_NON_ATTACKABLE_2))
        return Planner::TargetJudgement::Unasked;
    uint64 const guid = creature->GetGUID().GetRawValue();
    AwarenessRules::TargetAnswer const answer = Awareness::JudgeTarget(botAI, guid, Awareness::PullAsk::Now);
    judgedJoins = answer.joins.size;
    if (answer.take)
    {
        // Groups-guilds WS16d-1 (WS.40): the held target's fight begun alone, which a credit at the place makes held
        if (creature->GetGUID() == data.held.targetGuid && !bot->GetGroup())
            Planner::QuestFieldExec::NoteTaken(data.order, answer.weight, bot->GetLevel());
        return Planner::TargetJudgement::Take;
    }
    if (answer.asks)
        return Planner::TargetJudgement::Asked;
    if (answer.pull)
        return Planner::TargetJudgement::Pull;
    if (answer.reason == AwarenessRules::TargetReason::Unknown)
        return Planner::TargetJudgement::Unknown;
    Planner::QuestFieldExec::NoteJudged(data.order, Planner::TargetJudgement::Left, getMSTime());
    // Groups-guilds WS16d-3 (WS.40, PLAN 3.10 point 1): the danger entry is written at the judgement, the order's
    // lowest fight left at the bot's level, before the camp trigger's ask below reads the bot's memory. Only a
    // field order at its place works its node: a hand-in's or a walk's look judges creatures elsewhere, whose
    // entry would keep the bot from a node it never fought at (WSL3c review: entries at hand-in nodes hundreds
    // of yards from the fight)
    // WS20e (WS.83): only a fight the route refuses for the bot unhurt and not careful is an entry: the bot alone
    // at full health, as the route reads a lone bot (EliteQuest::LoneParty)
    Planner::QuestOrderRun& run = data.order;
    std::array<Planner::EliteQuest::Fighter, 1> const unhurt{
        Planner::EliteQuest::Fighter{Awareness::WorthHundredths(botAI), 100, bot->GetLevel()}};
    Planner::EliteQuest::Party const side = Planner::EliteQuest::FightStrength(unhurt);
    if (run.order.word == Planner::QuestOrderWord::Field && run.arrivedAt &&
        Planner::QuestFieldExec::NoteLeft(run, answer.weight, bot->GetLevel(), side))
    {
        // WS20e2: the row carries the unhurt side's strength beside the fight's (`danger_mark` alternative `own`)
        Planner::NoteDangerJudged(botAI, data.order.order, data.order.left, side.Ours());
        // Groups and guilds WS18d (WS.63): a new `left` judgement (a new lowest fight left) forgets the bot's
        // refusals, before the ask below: the camp the pair was refused at is no longer what it was
        QuestGroupBoard::Instance().ClearAsked(bot);
    }
    // Groups and guilds WS16d-2, WS18d: the sight trigger's cause left (WS.41), at every judgement (not only its
    // row), one look a QUEST_SCAN_MS
    AskBotsSeen(botAI, bot, nullptr, QuestGroupBoard::Trigger::Left, data.order.campLookMs);
    NoteLeftRow(bot, leftRows, creature, answer);
    return Planner::TargetJudgement::Left;
}

Planner::TargetJudgement NewRpgDoQuestAction::JudgeAssist(Creature* creature)
{
    // As Judge, without what an order's judgement writes: a mate's foe is not a target of the order's node, so one
    // awareness leaves neither counts toward the order's danger end nor writes a danger entry (WS18e)
    judgedJoins = 0;
    if (bot->IsFriendlyTo(creature))
        return Planner::TargetJudgement::Unasked;
    AwarenessRules::TargetAnswer const answer = Awareness::JudgeTarget(botAI, creature->GetGUID().GetRawValue());
    judgedJoins = answer.joins.size;
    if (answer.take)
        return Planner::TargetJudgement::Take;
    if (answer.reason == AwarenessRules::TargetReason::Unknown)
        return Planner::TargetJudgement::Unknown;
    NoteLeftRow(bot, leftRows, creature, answer);
    return Planner::TargetJudgement::Left;
}

bool NewRpgDoQuestAction::AssistHolds(Creature* creature) const
{
    ThreatManager const& threat = creature->GetThreatMgr();
    if (threat.IsThreatenedBy(bot))
        return true;
    if (Group* const group = bot->GetGroup())
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
            if (Player* const member = ref->GetSource(); Present(bot, member) && threat.IsThreatenedBy(member))
                return true;
    return false;
}

bool NewRpgDoQuestAction::EndAssist(NewRpgInfo::DoQuest& data, Creature* creature)
{
    // Groups-guilds WS18e: a mate's foe is held while it fights a present member or the bot (no order's validity: it
    // is off the order); one no longer in such a fight, or tapped by another group, is let go, not passed over
    if (SoughtTarget::Open(bot, creature) && AssistHolds(creature))
        return false;
    Trace(bot, "assist_end", "over", data.held.engagedMs / 1000.0f, data.questId,
          {{"entry", static_cast<float>(creature->GetEntry())}});
    ClearTarget(data);
    return true;
}

void NewRpgDoQuestAction::AskSpotAgain(NewRpgInfo::DoQuest& data,
                                       std::vector<Planner::QuestFieldExec::Candidate>& candidates)
{
    // Groups-guilds WS18e-b: a look at the group's held stop whose judgement left its targets asks the spot again. The
    // left judgement at the place wrote the node's danger entry (Judge), which makes the stop a party stop for the
    // member (QuestGroupRules::PartyStop): the party wait comes first, before awareness's wait aside ends the order
    // `danger` (party-away-lead: the lead's own order took the stop before the group's plan marked it)
    using Planner::QuestFieldExec::SpotWord;
    Planner::QuestOrderRun& run = data.order;
    if (!AwarenessRules::LeftInLatestLook(run.arrivedAt, run.lastLeft, data.lastScan))
        return;
    std::optional<Planner::QuestFieldExec::SpotChoice> const again =
        NewRpgInternal::AskSpot(bot, run, candidates, data.questId);
    if (!again || (again->word != SpotWord::Walk && again->word != SpotWord::Stay))
        return;
    run.spotWord = static_cast<uint8>(1 + static_cast<uint8>(again->word));
    run.spotX = again->x;
    run.spotY = again->y;
    Planner::QuestFieldExec::NoteWait(run, Planner::OrderWaitKind::Group, getMSTime());
}

bool NewRpgDoQuestAction::TakeAssist(NewRpgInfo::DoQuest& data)
{
    // The look owns a mate's fight where the stock pickers leave it (QuestGroupAssist::LookOwns: a questing group's
    // member, any leader, on an order, out of a fight; the combat engine answers what attacks the bot), for a bot that
    // starts fights (a test's nofight)
    if (!TestConstraints::StartsFights(botAI->testConstraints) || !QuestGroupAssist::LookOwns(botAI))
        return false;
    Group* const group = bot->GetGroup();
    // The present mates (WS.50, as the party wait counts them) within helpYards, at most a full group's: the creatures
    // in a fight with each (its threatened-by list, as AttackersValue reads a player's attackers) that the bot may
    // fight
    float const help = AwarenessRules::STRENGTH.helpYards;
    std::vector<Planner::QuestGroupRules::AssistFoe> foes;
    std::vector<Creature*> creatures;
    uint32 mates = 0;
    for (GroupReference* ref = group->GetFirstMember(); ref && mates + 1 < MAXGROUPSIZE; ref = ref->next())
    {
        Player* const member = ref->GetSource();
        if (!Present(bot, member))
            continue;
        ++mates;
        float const mateYards = member->GetExactDist2d(bot);
        if (!Planner::QuestGroupRules::BesideMate(mateYards, help))
            continue;  // AssistPick's own test, before the threat list is read
        for (auto const& [guid, threat] : member->GetThreatMgr().GetThreatenedByMeList())
        {
            Creature* const creature = threat ? threat->GetOwner() : nullptr;
            if (!creature || creature->GetMap() != bot->GetMap() || !SoughtTarget::Open(bot, creature) ||
                Planner::QuestExec::Remembered(data.passed, creature->GetGUID()) || !bot->IsValidAttackTarget(creature))
                continue;
            foes.push_back({mateYards, bot->GetExactDist2d(creature)});
            creatures.push_back(creature);
        }
    }
    // The nearest first; one awareness leaves or does not know gives way to the next, as the order's pick
    // (QuestFieldExec::PickJudged)
    while (std::optional<std::size_t> const at = Planner::QuestGroupRules::AssistPick(foes, help))
    {
        Creature* const creature = creatures[*at];
        Planner::TargetJudgement const judged = JudgeAssist(creature);
        if (judged != Planner::TargetJudgement::Take && judged != Planner::TargetJudgement::Unasked)
        {
            foes.erase(foes.begin() + static_cast<std::ptrdiff_t>(*at));
            creatures.erase(creatures.begin() + static_cast<std::ptrdiff_t>(*at));
            continue;
        }
        // A held target of the order's own (the switch look, EngageTarget) is let go, not passed over
        ClearTarget(data);
        data.lastScan = getMSTime();
        data.held.targetGuid = creature->GetGUID();
        data.held.targetPos = WorldPosition(bot->GetMapId(), creature->GetPositionX(), creature->GetPositionY(),
                                            creature->GetPositionZ());
        data.held.assist = true;
        // The look holds no target of the group's spot: no busy mark and no spot step while the fight is helped
        data.order.spotBusyMs = 0;
        data.order.spotWord = 0;
        Trace(bot, "assist", "mate", foes[*at].foeYards, data.questId,
              {{"entry", static_cast<float>(creature->GetEntry())},
               {"mate_yards", foes[*at].mateYards},
               {"foes", static_cast<float>(foes.size())}});
        return true;
    }
    return false;
}
