/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PvpThreat.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>

#include "Awareness.h"
#include "AwarenessRules.h"
#include "CellImpl.h"
#include "Chat.h"
#include "CombatManager.h"
#include "Corpse.h"
#include "EventLog.h"
#include "GameTime.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PvpFlag.h"
#include "StringFormat.h"
#include "Timer.h"
#include "Tokenize.h"
#include "WorldPvp.h"

namespace WorldPvp
{
namespace
{
using AwarenessRules::Picture;
using AwarenessRules::Seen;

static_assert(THREATS_MAX == AwarenessRules::PICTURE_SIZE, "a picture's units are all threats at most");

bool IsEnemyPlayer(Seen const& seen)
{
    return seen.type == AwarenessRules::UnitType::Player && seen.side != AwarenessRules::Side::Ally;
}

ThreatGate GateOf(PlayerbotAI* botAI, uint32_t nowMs)
{
    ThreatGate gate;
    gate.on = Enabled() && StartsByRules(botAI);
    if (!gate.on)
        return gate;
    BotEnthusiasm const& state = ReadEnthusiasm(botAI, nowMs);
    gate.company = InCompany(state) || state.realMaster;
    gate.prohibitedZone = state.prohibitedZone;
    return gate;
}

// The bot entered on this player, or fights it and has not left that fight. A caster that chases holds it only as its
// current target. The dead fight nobody, though the pick outlives the bot
bool Fought(PlayerbotAI* botAI, Player* bot, uint64_t guid, uint32_t nowMs)
{
    BotEnthusiasm const* const state = botAI->enthusiasm.get();
    if (!state || state->left || !bot->IsAlive())
        return false;
    if (IsPick(*state, guid, nowMs) || bot->GetCombatManager().IsInCombatWith(ObjectGuid(guid)))
        return true;
    Unit const* const target =
        state->engaged ? botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get() : nullptr;
    return target && target->GetGUID().GetRawValue() == guid;
}

// The height a player's is measured from: a ghost rises at its corpse, whatever the height it looks from
float JudgedZ(Player* bot, Picture const& picture)
{
    Corpse const* const corpse = bot->IsAlive() ? nullptr : bot->GetCorpse();
    return corpse ? corpse->GetPositionZ() : picture.self.z;
}

ThreatFacts FactsOf(PlayerbotAI* botAI, Player* bot, Picture const& picture, Seen const& seen, uint32_t nowMs)
{
    ThreatFacts facts;
    facts.flagged = seen.pvpFlagged;
    facts.fought = facts.flagged && Fought(botAI, bot, seen.guid, nowMs);
    facts.colour = ColourOf(picture.self.level, static_cast<uint32_t>(picture.self.level + seen.levelDiff));
    facts.heightYards = seen.z - JudgedZ(bot, picture);
    return facts;
}

// The picture's living players for BalanceAgainst, made when the first enemy needs them. A dead bot counts as whole:
// the question is whether it would want the fight once it lives
class Sides
{
public:
    Sides(Player const* bot, Picture const& picture) : _bot(bot), _picture(picture) {}

    float ShiftAgainst(std::size_t slot)
    {
        if (!_count)
            Fill();
        EnthusiasmValues const& values = EnthusiasmConfigValues();
        std::span<SidePlayer const> const players(_players.data(), _count);
        return BalanceJoinShift(BalanceAgainst(players, _at[slot], _picture.self.level, values), values);
    }

private:
    void Fill()
    {
        AwarenessRules::Self const& self = _picture.self;
        _players[_count++] = {self.x, self.y, true, Colour::Yellow, _bot->IsAlive() ? self.healthPct / 100.0f : 1.0f};
        for (std::size_t i = 0; i < _picture.count; ++i)
        {
            Seen const& seen = _picture.units[i];
            if (seen.type != AwarenessRules::UnitType::Player)
                continue;
            _at[i] = _count;
            _players[_count++] = {seen.x, seen.y, seen.side == AwarenessRules::Side::Ally,
                                  ColourOf(self.level, static_cast<uint32_t>(self.level + seen.levelDiff)),
                                  seen.healthPct / 100.0f};
        }
    }

    Player const* _bot;
    Picture const& _picture;
    std::array<SidePlayer, AwarenessRules::PICTURE_SIZE + 1> _players{};
    std::array<std::size_t, AwarenessRules::PICTURE_SIZE> _at{};
    std::size_t _count = 0;
};

// Whether a flagged enemy the bot sees stands within THREAT_LOOK_YARDS: a grid visit of the players alone
struct FlaggedEnemySearch
{
    Player* bot;
    bool found = false;

    void Visit(PlayerMapType& players)
    {
        for (PlayerMapType::iterator itr = players.begin(); itr != players.end() && !found; ++itr)
        {
            Player* const player = itr->GetSource();
            found = player != bot && player->IsInWorld() && player->IsAlive() && ShowsEnemyFlag(bot, player) &&
                    player->GetExactDist2d(bot) <= THREAT_LOOK_YARDS && player->InSamePhase(bot) &&
                    bot->CanSeeOrDetect(player);
        }
    }

    template <class NOT_INTERESTED>
    void Visit(GridRefMgr<NOT_INTERESTED>&)
    {
    }
};

void Record(Player* bot, char const* row, HeldThreat const& threat, ThreatEnd end, uint32_t nowMs)
{
    EventLog::Emit(bot, EventLog::EventType::PvpThreat, row, ObjectGuid(threat.guid).GetCounter(),
                   ThreatAmount(threat, bot->IsPvP(), end, nowMs));
}
}  // namespace

bool KeepsAway(PlayerbotAI* botAI) { return ThreatsApply(GateOf(botAI, getMSTime())); }

bool PicksItsPlaces(PlayerbotAI* botAI)
{
    if (!Enabled())
        return false;
    BotEnthusiasm const& state = ReadEnthusiasm(botAI, getMSTime());
    return !InCompany(state) && !state.realMaster;
}

bool ShowsEnemyFlag(Player const* bot, Player* player)
{
    // On a flight path and in a sanctuary nobody attacks a player nor is attacked by one, whichever side stands there
    return player->GetTeamId() != bot->GetTeamId() && player->IsPvP() && !player->IsGameMaster() &&
           !player->IsInFlight() && !bot->IsInFlight() && !player->IsInSanctuary() && !bot->IsInSanctuary() &&
           !sPlayerbotAIConfig.IsPvpProhibited(player->GetZoneId(), player->GetAreaId());
}

Threat ThreatOf(PlayerbotAI* botAI, Player* player)
{
    ThreatMemo const* const memo = botAI && player ? botAI->pvpThreats.get() : nullptr;
    if (!memo || !memo->count)
        return Threat::None;
    Player* const bot = botAI->GetBot();
    uint64_t const guid = player->GetGUID().GetRawValue();
    uint32_t const nowMs = getMSTime();
    Threat const threat = ThreatFrom(*memo, guid, bot->IsPvP(), nowMs);
    if (threat == Threat::None || !Enabled() || !StartsByRules(botAI) || !player->IsAlive() ||
        !ShowsEnemyFlag(bot, player) || Fought(botAI, bot, guid, nowMs))
        return Threat::None;
    return threat;
}

NearThreats LookForThreats(PlayerbotAI* botAI)
{
    NearThreats threats;
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    if (!Enabled() || !bot || !bot->IsInWorld() || !bot->IsAlive() || bot->IsInFlight() || !StartsByRules(botAI))
        return threats;
    uint32_t const nowMs = getMSTime();
    if (botAI->enthusiasm && InOwnFight(*botAI->enthusiasm, nowMs))
        return threats;
    if (getMSTimeDiff(botAI->pvpLookMs, nowMs) >= THREAT_SEARCH_MS && !Awareness::OpenWorldPicture(botAI))
    {
        PerfMonitorScope scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "WorldPvp look")
                                                        : nullptr);
        botAI->pvpLookMs = nowMs;
        FlaggedEnemySearch search{bot};
        if (ThreatsApply(GateOf(botAI, nowMs)))
            Cell::VisitObjects(bot, search, THREAT_LOOK_YARDS);
        if (search.found)
            Awareness::Look(botAI);
    }
    ThreatMemo* const memo = botAI->pvpThreats.get();
    for (std::size_t i = 0; memo && i < memo->count; ++i)
    {
        Player* const player = ObjectAccessor::GetPlayer(*bot, ObjectGuid(memo->held[i].guid));
        float const yards = player ? player->GetExactDist2d(bot) : THREAT_KEEP_LOOK_YARDS + 1.0f;
        Threat const threat = NearBy(memo->held[i], yards) ? ThreatOf(botAI, player) : Threat::None;
        // One that hid is nowhere: the bot keeps away from no place it cannot know
        if (threat == Threat::None || !bot->CanSeeOrDetect(player))
            continue;
        threats.threat = threat;
        // In their order by distance; the farthest falls out of a full answer
        std::size_t at = std::min(threats.count, threats.each.size() - 1);
        if (threats.count == threats.each.size() && threats.each[at].yards <= yards)
            continue;
        threats.count = at + 1;
        for (; at > 0 && threats.each[at - 1].yards > yards; --at)
            threats.each[at] = threats.each[at - 1];
        threats.each[at] = {player, yards};
    }
    return threats;
}

void MarkThreats(PlayerbotAI* botAI, Player* bot, Picture& picture, uint32_t nowMs)
{
    std::unique_ptr<ThreatMemo>& memo = botAI->pvpThreats;
    bool const known = memo && memo->count;
    if (!known && std::none_of(picture.units.begin(), picture.units.begin() + picture.count,
                               [](Seen const& seen) { return seen.pvpFlagged; }))
        return;
    PerfMonitorScope scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "WorldPvp threats")
                                                    : nullptr);
    auto const ended = [&](HeldThreat const& threat, ThreatEnd end)
    { Record(bot, THREAT_ROW_END, threat, end, nowMs); };
    if (!ThreatsApply(GateOf(botAI, nowMs)))
    {
        if (known)
            EndThreats(*memo, ThreatEnd::Closed, ended);
        return;
    }
    if (!memo)
        memo = std::make_unique<ThreatMemo>();
    BeginLook(*memo, nowMs, ended);
    ThreatWish const wish = WishOf(*botAI->enthusiasm, nowMs, EnthusiasmConfigValues());
    float const reach = ThreatReachYards(bot->IsPvP() ? Threat::Attackable : Threat::Near);
    Sides sides(bot, picture);
    // WP62: a start on a player the bot has a grudge against has the lower threshold, so it does not keep away from one
    // it would begin that fight with
    auto const grudge = [&](Seen const& seen)
    {
        return GrudgePoints(*botAI->enthusiasm, ObjectGuid(seen.guid).GetCounter(),
                            static_cast<uint32_t>(GameTime::GetGameTime().count()), EnthusiasmConfigValues());
    };
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen& seen = picture.units[i];
        if (!IsEnemyPlayer(seen) || (!seen.pvpFlagged && !memo->Find(seen.guid)))
            continue;
        ThreatFacts const facts = FactsOf(botAI, bot, picture, seen, nowMs);
        ThreatAnswer const answer = JudgeThreat(
            facts, wish, memo->Find(seen.guid) != nullptr, [&]() { return sides.ShiftAgainst(i) - grudge(seen); },
            [&]()
            {
                Player* const enemy = ObjectAccessor::GetPlayer(*bot, ObjectGuid(seen.guid));
                return enemy && WouldJoin(botAI, enemy);
            });
        float const yards = AwarenessRules::PlanarDistance(seen.x, seen.y, picture.self.x, picture.self.y);
        ThreatNote const note = NoteThreat(*memo, seen.guid, facts, answer, yards, nowMs);
        if (note.began)
            Record(bot, THREAT_ROW_BEGIN, note.threat, ThreatEnd::None, nowMs);
        if (note.end != ThreatEnd::None)
            ended(note.threat, note.end);
        if (note.holds)
        {
            seen.reachYards = reach;
            seen.bandYards = bot->IsAlive() ? REACH_HEIGHT_YARDS : AwarenessRules::NO_BAND_YARDS;
        }
    }
    EndLook(*memo, AwarenessRules::HoldsEveryone(picture), nowMs, ended);
}

bool HandleThreatsCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest)
{
    constexpr std::string_view EXPECT = "expect=";
    Player* const bot = botAI->GetBot();
    if (!bot || !bot->IsInWorld())
    {
        handler->SendErrorMessage("FIGHT threats: the bot is not in the world");
        return false;
    }
    while (!rest.empty() && rest.back() == ' ')
        rest.remove_suffix(1);
    // By name: the answer wanted, and the reason when one is given
    std::map<std::string, std::string> wanted;
    bool const check = rest.starts_with(EXPECT) && rest.size() > EXPECT.size();
    bool usage = !check && !rest.empty();
    if (check)
        for (std::string_view const item : Acore::Tokenize(rest.substr(EXPECT.size()), ',', false))
        {
            std::size_t const colon = item.find(':');
            std::string_view const answer = colon == std::string_view::npos ? "" : item.substr(colon + 1);
            bool const word = std::any_of(THREAT_WORDS.begin(), THREAT_WORDS.end(),
                                          [answer](char const* known) { return answer.starts_with(known); });
            usage = usage || !colon || !word;
            wanted[std::string(item.substr(0, colon))] = answer;
        }
    if (usage)
    {
        handler->SendErrorMessage(
            "Usage: .playerbots fight threats <bot> [expect=<player>:<none|near|attackable>[:<why>],..]");
        return false;
    }

    Picture const& picture = Awareness::Look(botAI);
    uint32_t const nowMs = getMSTime();
    ThreatGate const gate = GateOf(botAI, nowMs);
    ThreatWish wish;
    if (gate.on)
        wish = WishOf(*botAI->enthusiasm, nowMs, EnthusiasmConfigValues());
    bool const flagged = bot->IsPvP();
    handler->PSendSysMessage(
        "FIGHT threats: {} on {} company {} zone {} flag {} value {:.2f} line {:.2f} threshold {:.2f} near {}",
        bot->GetName(), gate.on ? 1 : 0, gate.company ? 1 : 0, gate.prohibitedZone ? 1 : 0, flagged ? 1 : 0, wish.value,
        wish.line, wish.threshold, LookForThreats(botAI).count);

    Sides sides(bot, picture);
    std::string wrong;
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& seen = picture.units[i];
        if (!IsEnemyPlayer(seen))
            continue;
        Player* const player = ObjectAccessor::GetPlayer(*bot, ObjectGuid(seen.guid));
        std::string const name = player ? player->GetName() : "?";
        HeldThreat const* const held = botAI->pvpThreats ? botAI->pvpThreats->Find(seen.guid) : nullptr;
        Threat const threat = ThreatOf(botAI, player);
        ThreatFacts const facts = FactsOf(botAI, bot, picture, seen, nowMs);
        std::string answer = Word(threat);
        if (threat != Threat::None && held)
            answer += std::string(":") + Word(held->why);
        handler->PSendSysMessage(
            "FIGHT threats: {} sees {}:{} {:.1f} yd height {:.1f} colour {} flagged {} fought {} shift {:.2f} reach "
            "{:.0f} "
            "for {} s",
            bot->GetName(), name, answer,
            AwarenessRules::PlanarDistance(seen.x, seen.y, picture.self.x, picture.self.y), facts.heightYards,
            Word(facts.colour), facts.flagged ? 1 : 0, facts.fought ? 1 : 0, sides.ShiftAgainst(i), seen.reachYards,
            held ? (nowMs - held->sinceMs) / 1000 : 0);
        auto const want = wanted.find(name);
        if (want == wanted.end())
            continue;
        // The answer alone, or with its reason
        if (want->second != answer && want->second != Word(threat))
            wrong += Acore::StringFormat(" want {}:{} got {}", name, want->second, answer);
        wanted.erase(want);
    }
    // One the bot does not see proves nothing
    for (auto const& [name, answer] : wanted)
        wrong += Acore::StringFormat(" {}:{} not in the picture", name, answer);
    if (check)
    {
        std::string const line = Acore::StringFormat("FIXTURE check {}: {} threats, {}", bot->GetName(),
                                                     wrong.empty() ? "ok," : "gap," + wrong + ";", rest);
        LOG_INFO("playerbots", "{}", line);
        handler->SendSysMessage(line);
    }
    return true;
}
}  // namespace WorldPvp
