/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GrindTargetValue.h"

#include <algorithm>
#include <array>
#include <memory>
#include <vector>

#include "Awareness.h"
#include "AwarenessRules.h"
#include "KillValues.h"
#include "NewRpgHelpers.h"
#include "NewRpgInfo.h"
#include "PlannerBotState.h"
#include "Playerbots.h"
#include "PvpCover.h"
#include "QuestFieldExec.h"
#include "QuestGroupBoard.h"
#include "ReachRule.h"
#include "ReputationMgr.h"
#include "ServerFacade.h"
#include "SharedDefines.h"
#include "Timer.h"
#include "WorldLog.h"

namespace
{
// How often grind asks whether the bot's log changed since its kill values were built (questing-2 QS25b)
constexpr uint32 VALUES_CHECK_MS = 5000;

// AW55: a `target` row judged in the careful stretch after a death carries the alternative `careful` 1; others none
WorldLogFormat::Alternatives CarefulMark(bool careful)
{
    return careful ? WorldLogFormat::Alternatives{{"careful", 1.0f}} : WorldLogFormat::Alternatives{};
}
}  // namespace

// Logic cost LG6b: the possible-targets list one calculation reads. Every pass of the assist loop that reaches the list
// takes the one read first while the ms clock and the second stand: no pass writes what the list reads (a pass that
// asks the awareness pick ends the loop), and the clocks are its only other inputs (the quest engage window, the PvP
// level hash), so a read again would give the same list. Every unit in it passed the bot's line-of-sight test in
// NearestUnitsValue::Calculate with nothing moved since (that read, this step's kept list under the same stamp, or an
// earlier pass), so grind casts no ray of its own at it
struct GrindTargetValue::Listed
{
    GuidVector targets;
    uint32 ms = 0;
    std::time_t second = 0;
    bool read = false;
};

Unit* GrindTargetValue::Calculate()
{
    KeepValues();
    _pulled.Clear();
    uint32 memberCount = 1;
    Group* group = bot->GetGroup();
    if (group)
        memberCount = group->GetMembersCount();

    Unit* target = nullptr;
    uint32 assistCount = 0;
    // AW54: one pick per calculation, so one wait is one walk
    bool picked = false;
    Listed listed;
    while (!target && !picked && assistCount < memberCount)
        target = FindTargetForGrinding(assistCount++, picked, listed);

    return target;
}

Unit* GrindTargetValue::FindTargetForGrinding(uint32 assistCount, bool& picked, Listed& listed)
{
    Group* group = bot->GetGroup();
    Player* master = GetMaster();

    if (master &&
        (master == bot || !ReachRule::InReach(bot, master) || master->IsBeingTeleported() || !GET_PLAYERBOT_AI(master)))
        master = nullptr;

    // Groups and guilds WS18e: out of combat the attackers are a mate's, whose fight is the quest look's there
    // (QuestGroupAssist::LookOwns)
    GuidVector attackers;
    if (!QuestGroupAssist::LookOwns(botAI))
        attackers = context->GetValue<GuidVector>("attackers")->Get();
    for (ObjectGuid const guid : attackers)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsAlive())
            continue;

        return unit;
    }

    // Questing-3 QT29: a field order at its place chooses the bot's next fight alone (QuestFieldExec::ChoosesFights;
    // the distance to its aim as the executor measures it), while its executor runs (the bot's rpg strategy); grind
    // keeps what attacks the bot (above)
    NewRpgInfo::DoQuest const* const quest = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    bool const onOrder = quest != nullptr;
    if (onOrder &&
        Planner::QuestFieldExec::ChoosesFights(quest->order, bot->GetMapId(), bot->GetDistance(quest->pos)) &&
        botAI->HasStrategy("new rpg", BOT_STATE_NON_COMBAT))
        return nullptr;

    uint32 const ms = getMSTime();
    std::time_t const second = GetEpochTime().count();
    if (!listed.read || listed.ms != ms || listed.second != second)
    {
        listed.targets = *context->GetValue<GuidVector>("possible targets");
        listed.ms = ms;
        listed.second = second;
        listed.read = true;
    }
    GuidVector const& targets = listed.targets;
    if (targets.empty())
        return nullptr;

    std::shared_ptr<Planner::QuestFields::KillValues const> const values = botAI->planner.killValues;
    struct Found
    {
        Unit* unit;
        bool valued;
        float distance;
    };
    std::vector<Found> found;
    bool const judged = !bot->InBattleground();

    for (ObjectGuid const guid : targets)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!unit)
            continue;

        if (!unit->IsInWorld() || unit->IsDuringRemoveFromWorld())
            continue;

        if (unit->ToCreature() && !unit->ToCreature()->GetCreatureTemplate()->lootid &&
            bot->GetReactionTo(unit) >= REP_NEUTRAL)
            continue;

        if (!bot->IsHostileTo(unit) && unit->GetNpcFlags() != UNIT_NPC_FLAG_NONE)
            continue;

        if (!bot->isHonorOrXPTarget(unit))
            continue;

        if (abs(bot->GetPositionZ() - unit->GetPositionZ()) > INTERACTION_DISTANCE)
            continue;

        if (!bot->InBattleground() && GetTargetingPlayerCount(unit) > assistCount)
            continue;

        // if (!bot->InBattleground() && master && master->GetDistance(unit) >= sPlayerbotAIConfig.GrindDistance &&
        // !sRandomPlayerbotMgr.IsRandomBot(bot)) continue;

        // Bots in bot-groups no have a more limited range to look for grind target
        if (!bot->InBattleground() && master && botAI->HasStrategy("follow", BotState::BOT_STATE_NON_COMBAT) &&
            ServerFacade::instance().GetDistance2d(master, unit) > sPlayerbotAIConfig.LootDistance)
        {
            if (botAI->HasStrategy("debug grind", BotState::BOT_STATE_NON_COMBAT))
                botAI->TellMaster(chat->FormatWorldobject(unit) + " ignored (far from master).");
            continue;
        }

        // Logic cost LG6b: no ray here: the list's own test saw the unit (Listed)

        bool inactiveGrindStatus =
            botAI->rpgInfo.GetStatus() != RPG_WANDER_RANDOM && botAI->rpgInfo.GetStatus() != RPG_IDLE;

        float aggroRange = 30.0f;
        if (unit->ToCreature())
            aggroRange = std::min(30.0f, unit->ToCreature()->GetAggroRange(bot) + 10.0f);
        bool outOfAggro = unit->ToCreature() && bot->GetDistance(unit) > aggroRange;
        bool const hasValue =
            values && unit->ToCreature() && values->Of(Planner::FieldKind::Creature, unit->GetEntry()) > 0.0f;
        // questing WQ20: a bot on an order takes a quest target beyond aggro reach only by its executor's rule (the
        // order's place, the way's allowance); what comes at it is fought as before (a field order at its place:
        // only what attacks it, above). Questing-2 QS25b: off an order, beyond aggro reach only a kind worth
        // something to the bot's quests
        if (inactiveGrindStatus && outOfAggro && (onOrder || !hasValue))
            continue;

        // Grind's order (QS.25): a kind with a value first, then the nearest, to the bot or in a group to the nearest
        // living member
        float newDistance = 0.0f;
        bool measured = false;
        if (group)
        {
            for (Player* member : ReachRule::MembersInReach(bot))
            {
                if (!member->IsAlive())
                    continue;

                float const d = member->GetDistance(unit);
                if (!measured || d < newDistance)
                {
                    newDistance = d;
                    measured = true;
                }
            }
        }
        else
        {
            newDistance = bot->GetDistance(unit);
            measured = true;
        }

        if (measured)
            found.push_back(Found{unit, hasValue, newDistance});
    }
    // Awareness-7 AZ11 (AZ.4): none of the other side's people is a candidate: the pick looks at few, and a town's
    // guards would take every place
    if (judged)
        std::erase_if(found,
                      [this](Found const& each)
                      {
                          uint64 const guid = each.unit->GetGUID().GetRawValue();
                          if (!Awareness::LeftAsTown(botAI, guid))
                              return false;
                          AwarenessRules::TargetAnswer town;
                          town.reason = AwarenessRules::TargetReason::Town;
                          NoteLeft(guid, town, Awareness::WorthHundredths(botAI), false);
                          return true;
                      });
    if (found.empty())
        return nullptr;

    // World PvP WP67b: none beside a player the bot keeps away from while there is another. What fights the bot already
    // was taken above
    WorldPvp::Cover const cover = WorldPvp::LookForCover(botAI);
    if (cover.count)
    {
        auto const covered = std::stable_partition(
            found.begin(), found.end(), [&](Found const& each) { return !WorldPvp::Covers(cover, bot, each.unit); });
        // In a group the next pass adds what one more member fights: only the last one, which saw all, says there is no
        // open one
        if (covered == found.begin() && group && assistCount + 1 < group->GetMembersCount())
            return nullptr;
        bool const grinds = botAI->rpgInfo.GetStatus() == RPG_WANDER_RANDOM || botAI->rpgInfo.GetStatus() == RPG_IDLE;
        WorldPvp::CoverAct const act = WorldPvp::PickUnderCover(
            botAI, WorldPvp::CoverWork::Grind, covered != found.begin(), covered != found.end(), grinds);
        if (act == WorldPvp::CoverAct::Wait)
            return nullptr;
        if (act == WorldPvp::CoverAct::Open)
            found.erase(covered, found.end());
    }

    std::stable_sort(found.begin(), found.end(), [](Found const& a, Found const& b)
                     { return Planner::QuestFields::GrindBefore(a.valued, a.distance, b.valued, b.distance); });
    // A battleground has no rule of its own: its first in grind's order
    if (!judged)
        return found.front().unit;

    // AW54 (§3.9 part 4): the pick over grind's first, kinds with a value the better class; `wait` walks to its point
    // (AttackAnythingAction, Awareness::WaitPoint), `crowded` leaves the bot's status to go on. On a quest order the
    // grind does not wait: the executor holds off itself after its look (AW54d, Awareness::HoldOff on the same clock),
    // and a grind wait there would start or move that clock between the executor's looks (AW54c: a 30 s hold)
    std::array<Awareness::TargetOffer, AwarenessRules::PICK_CANDIDATES> offers{};
    std::size_t const count = std::min(found.size(), offers.size());
    for (std::size_t i = 0; i < count; ++i)
        offers[i] =
            Awareness::TargetOffer{found[i].unit->GetGUID().GetRawValue(), found[i].valued ? uint8(0) : uint8(1)};
    picked = true;
    // Awareness AS13 (AS.29): the state after a flight is read, not heard once: the pick is careful in the stretch
    // (PickTarget reads CareStretch); a danger is the order's to read (the quest executor)
    Awareness::TargetPick const pick = Awareness::PickTarget(botAI, offers.data(), count, !onOrder);
    std::uint32_t const worth = Awareness::WorthHundredths(botAI);
    for (std::size_t i = 0; i < pick.answer.judged; ++i)
        NoteLeft(offers[i].guid, pick.answer.answers[i], worth, pick.careful);
    if (pick.answer.act == AwarenessRules::PickAct::Take)
    {
        // Awareness-supervised AV8: one to draw out of its group is pulled, not attacked (AttackAnythingAction)
        if (pick.answer.answers[pick.answer.index].pull)
            _pulled = found[pick.answer.index].unit->GetGUID();
        return found[pick.answer.index].unit;
    }
    if (pick.rowDue)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Target, AwarenessRules::Word(pick.answer.act),
                           AwarenessRules::Word(pick.smallestReason), static_cast<float>(pick.smallest) / 1000.0f,
                           CarefulMark(pick.careful), worth);
    return nullptr;
}

// Questing-2 QS25b: the kill values kept fresh off an order too (on one, the order's count also builds them), the log
// read at most every VALUES_CHECK_MS and the values built anew only when it changed
void GrindTargetValue::KeepValues()
{
    uint32 const now = getMSTime();
    if (_valuesCheckMs && getMSTimeDiff(_valuesCheckMs, now) < VALUES_CHECK_MS)
        return;
    _valuesCheckMs = now;
    NewRpgHelpers::KeepLogKillValues(botAI, bot, _valuesLog);
}

// A candidate the pick left (INTERFACE.md §3.8): `decision target left <strong|many>`, the fight's strength as its
// value and the worth in hundredths as its ref, at most once per candidate and minute; in the careful stretch the
// alternative `careful` 1 (AW55). A candidate the picture does not hold writes no row (AW.4: what is unknown never
// makes an answer bolder)
void GrindTargetValue::NoteLeft(uint64 guid, AwarenessRules::TargetAnswer const& answer, std::uint32_t worth,
                                bool careful)
{
    if (answer.take || answer.pull || answer.reason == AwarenessRules::TargetReason::Unknown)
        return;

    std::time_t const now = GetEpochTime().count();
    auto const last = _leftRows.find(guid);
    if (!AwarenessRules::RowDue(last == _leftRows.end() ? 0 : static_cast<std::int64_t>(last->second), now))
        return;

    std::erase_if(_leftRows, [now](auto const& row) { return AwarenessRules::RowDue(row.second, now); });
    _leftRows[guid] = now;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Target, "left", AwarenessRules::Word(answer.reason),
                       static_cast<float>(answer.weight) / 1000.0f, CarefulMark(careful), worth);
}

uint32 GrindTargetValue::GetTargetingPlayerCount(Unit* unit)
{
    Group* group = bot->GetGroup();
    if (!group)
        return 0;

    uint32 count = 0;
    for (Player* member : ReachRule::MembersInReach(bot))
    {
        if (!member->IsAlive() || member == bot)
            continue;

        PlayerbotAI* botAI = GET_PLAYERBOT_AI(member);
        if ((botAI && *botAI->GetAiObjectContext()->GetValue<Unit*>("current target") == unit) ||
            (!botAI && member->GetTarget() == unit->GetGUID()))
            ++count;
    }

    return count;
}
