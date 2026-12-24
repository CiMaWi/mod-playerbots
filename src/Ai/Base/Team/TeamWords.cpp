/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "TeamWords.h"

#include <algorithm>
#include <array>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "GroupIntentsBot.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotTextMgr.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "TeamRead.h"
#include "Timer.h"
#include "WorldLog.h"

namespace
{
namespace Rules = TeamWordsRules;

bool Speaks(Player const* bot) { return bot->IsAlive() && !bot->HasUnitState(UNIT_STATE_LOST_CONTROL); }

float YardsToAPerson(Player const* bot, std::vector<Player*> const& persons)
{
    float yards = std::numeric_limits<float>::max();
    for (Player const* person : persons)
        yards = std::min(yards, bot->GetExactDist(person));
    return yards;
}

// The nearest bot that can speak does, of equals always the same one
bool IsSpeaker(Player const* bot, std::vector<Player*> const& team, std::vector<Player*> const& persons)
{
    if (!Speaks(bot))
        return false;
    float const own = YardsToAPerson(bot, persons);
    return std::none_of(team.begin(), team.end(),
                        [bot, own, &persons](Player* mate)
                        {
                            if (mate == bot || TeamRead::IsPerson(mate) || !Speaks(mate))
                                return false;
                            float const yards = YardsToAPerson(mate, persons);
                            return yards < own || (yards == own && mate->GetGUID() < bot->GetGUID());
                        });
}

Rules::Goal PhaseGoal(TeamRead::Store const& store)
{
    if (store.state.phase == TeamReadRules::Phase::Push)
        return {Rules::Kind::Push, store.state.unit};
    if (store.state.phase == TeamReadRules::Phase::Hold)
        return {Rules::Kind::Hold, store.state.unit};
    return {};
}

// Whom the bots of the team fight, its healers left out. The person needs no word about his own target
Rules::Goal TargetGoal(Player* bot, std::vector<Player*> const& team, TeamRead::Store const& store)
{
    // Known since the reading: a role costs a walk over talents
    auto const heals = [&store](Player const* mate)
    {
        auto const end = store.mates.begin() + store.mateCount;
        return std::any_of(store.mates.begin(), end, [mate](TeamRead::Store::Mate const& known)
                           { return known.guid == mate->GetGUID() && known.heals; });
    };
    std::array<std::uint64_t, TeamReadRules::MEMBERS_MAX> after{};
    std::size_t count = 0;
    for (Player* const mate : team)
        if (count < after.size() && mate->IsAlive() && !TeamRead::IsPerson(mate) && !heals(mate))
            after[count++] = GroupIntents::FoughtBy(bot, mate).GetRawValue();
    std::uint64_t const enemy = Rules::TeamTarget(after, count);
    return enemy ? Rules::Goal{Rules::Kind::Target, enemy} : Rules::Goal{};
}

// What everybody in the party has read is not said again, whoever said it
bool Allowed(Rules::Goal const& goal, TeamRead::Store const& own, std::vector<Player*> const& team, uint32 nowMs)
{
    return std::all_of(team.begin(), team.end(),
                       [&](Player* mate)
                       {
                           PlayerbotAI const* const mateAI = GET_PLAYERBOT_AI(mate);
                           return !mateAI || !mateAI->teamRead || mateAI->teamRead->instanceId != own.instanceId ||
                                  mateAI->teamRead->words.Allow(goal, nowMs);
                       });
}

void Say(PlayerbotAI* botAI, Rules::Goal const& goal, Player* about)
{
    struct Words
    {
        std::string_view log;
        char const* text;
        char const* fallback;
    };
    Player* const bot = botAI->GetBot();
    Words words{"target", "arena_call_target", "on %name"};
    if (goal.kind == Rules::Kind::Push)
        words = {"push", "arena_call_push", "now, all on %name"};
    else if (goal.kind == Rules::Kind::Hold)
        words = about == bot                ? Words{"hold", "arena_call_help_me", "help me"}
                : TeamRead::IsPerson(about) ? Words{"hold", "arena_call_careful", "%name, careful, get back"}
                                            : Words{"hold", "arena_call_help", "help %name"};
    botAI->SayToParty(
        PlayerbotTextMgr::instance().GetBotTextOrDefault(words.text, words.fallback, {{"%name", about->GetName()}}));
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::SideCall, words.log, "arena", 0.0f,
                       {{"x", bot->GetPositionX()}, {"y", bot->GetPositionY()}}, about->GetGUID().GetCounter());
}
}  // namespace

void TeamWords::Update(PlayerbotAI* botAI, uint32 nowMs)
{
    if (getMSTimeDiff(botAI->teamWordsMs, nowMs) < LOOK_MS)
        return;
    botAI->teamWordsMs = nowMs;

    Player* const bot = botAI->GetBot();
    if (TeamRead::IsPerson(bot))
        return;  // a character that its player lets play itself says nothing in his name
    std::vector<Player*> const team = ReachRule::MembersInReach(bot);
    std::vector<Player*> persons;
    std::copy_if(team.begin(), team.end(), std::back_inserter(persons),
                 [](Player* mate) { return mate->IsAlive() && TeamRead::IsPerson(mate); });
    TeamRead::Store* const store = persons.empty() ? nullptr : TeamRead::Of(botAI);
    if (!store)
        return;

    // Everybody watches, so that whoever becomes the nearest knows what is new
    store->words.phase.See(PhaseGoal(*store), nowMs);
    store->words.target.See(TargetGoal(bot, team, *store), nowMs);
    Rules::Goal const goal =
        store->words.News(nowMs, [&](Rules::Goal const& news) { return Allowed(news, *store, team, nowMs); });
    if (goal.kind == Rules::Kind::None || !IsSpeaker(bot, team, persons))
        return;

    ObjectGuid const unit(goal.unit);
    Player* const about = ObjectAccessor::GetPlayer(*bot, unit);
    bool const followed =
        goal.kind == Rules::Kind::Target && std::all_of(persons.begin(), persons.end(), [bot, unit](Player* person)
                                                        { return GroupIntents::FoughtBy(bot, person) == unit; });
    if (!about || !about->IsAlive() || followed)
        return;

    store->words.Say(goal, nowMs);
    Say(botAI, goal, about);
}
