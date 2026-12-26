/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PvpFlag.h"

#include <memory>
#include <string>
#include <vector>

#include "Awareness.h"
#include "AwarenessRules.h"
#include "BotKind.h"
#include "BotKindRules.h"
#include "CellImpl.h"
#include "Chat.h"
#include "EventLog.h"
#include "GameTime.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "ObjectAccessor.h"
#include "Opcodes.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "RandomPlayerbotMgr.h"
#include "Timer.h"
#include "World.h"
#include "WorldPacket.h"
#include "WorldPvp.h"
#include "WorldPvpConfig.h"
#include "WorldSession.h"

namespace WorldPvp
{
namespace
{
// The core's timer from the last hostile act to the end of the flag (Player::UpdatePvPFlag)
constexpr int64 CORE_TIMER_SECONDS = 300 + 5;
static_assert(AwarenessRules::PLAYER_WAIT_SECONDS > CORE_TIMER_SECONDS, "a ghost waits its flag out (WP61)");

// A picture is up to 3 s old. A bot farther from where it was taken than a mount gets in that time was moved there by a
// teleport, so the picture shows another place
constexpr float PICTURE_MOVED_YARDS = 50.0f;

// The reasons a bot has at its first update after login, when the core has applied its saved wish: that wish is the
// bot's own choice while its restored enthusiasm would still fight (KeepsWish), else one nobody asked for
uint8_t LoginReasons(PlayerbotAI* botAI)
{
    Player const* const bot = botAI->GetBot();
    if (!Enabled() || !bot || !bot->HasPlayerFlag(PLAYER_FLAGS_IN_PVP))
        return 0;
    ChoiceNumbers const choice = ReadChoice(botAI);
    return KeepsWish(true, choice.restored, choice.value, choice.line) ? FlagBit(FlagReason::Willing) : 0;
}

FlagState& StateOf(PlayerbotAI* botAI)
{
    std::unique_ptr<FlagState>& own = botAI->pvpFlag;
    if (!own)
    {
        own = std::make_unique<FlagState>();
        own->reasons |= LoginReasons(botAI);
    }
    return *own;
}

FlagFacts FactsOf(Player* bot)
{
    FlagFacts facts;
    facts.forcedGround = bot->InBattleground() || bot->InArena() || bot->pvpInfo.IsHostile;
    facts.alive = bot->IsAlive();
    facts.wish = bot->HasPlayerFlag(PLAYER_FLAGS_IN_PVP);
    facts.flagged = bot->IsPvP();
    facts.timer = bot->pvpInfo.EndTimer != 0;
    return facts;
}

// The client's own request. One byte sets the wish; any other size would toggle it
void Request(Player* bot, bool up)
{
    WorldPacket packet(CMSG_TOGGLE_PVP, 1);
    packet << uint8(up ? 1 : 0);
    bot->GetSession()->HandleTogglePvP(packet);
}
}  // namespace

bool Enabled() { return sPlayerbotAIConfig.WorldPvp.Enable; }

bool EnemyPlayerNear(PlayerbotAI* botAI, Player* bot)
{
    PerfMonitorScope scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "WorldPvp flag") : nullptr);
    Acore::AnyPlayerInObjectRangeCheck check(bot, AwarenessRules::PICTURE_YARDS, true, true);
    AwarenessRules::Picture const* const picture = Awareness::OpenWorldPicture(botAI);
    if (picture && bot->GetExactDist2d(picture->self.x, picture->self.y) <= PICTURE_MOVED_YARDS)
    {
        for (std::size_t i = 0; i < picture->count; ++i)
        {
            AwarenessRules::Seen const& seen = picture->units[i];
            Player* const player = seen.type == AwarenessRules::UnitType::Player
                                       ? ObjectAccessor::GetPlayer(*bot, ObjectGuid(seen.guid))
                                       : nullptr;
            if (player && player->GetTeamId() != bot->GetTeamId() && check(player))
                return true;
        }
        if (AwarenessRules::HoldsEveryone(*picture))
            return false;
    }
    std::vector<Player*> players;
    Acore::PlayerListSearcher<Acore::AnyPlayerInObjectRangeCheck> searcher(bot, players, check);
    Cell::VisitObjects(bot, searcher, AwarenessRules::PICTURE_YARDS);
    for (Player* const player : players)
        if (player->GetTeamId() != bot->GetTeamId() && bot->CanSeeOrDetect(player))
            return true;
    return false;
}

bool Raise(PlayerbotAI* botAI, FlagReason reason)
{
    return botAI && botAI->IsPersistentBot() && RaiseReason(StateOf(botAI), reason, Enabled());
}

void Drop(PlayerbotAI* botAI, FlagReason reason)
{
    if (botAI && botAI->pvpFlag)
        DropReason(*botAI->pvpFlag, reason);
}

uint8_t Reasons(PlayerbotAI const* botAI) { return botAI && botAI->pvpFlag ? botAI->pvpFlag->reasons : 0; }

void UpdateFlag(PlayerbotAI* botAI, Player* bot, uint32_t nowMs)
{
    if (!Enabled() || !botAI->IsPersistentBot())
        return;
    FlagState& state = StateOf(botAI);
    NoteChoice(botAI, bot, nowMs);
    uint32 const zone = bot->GetZoneId();
    if (FlagRests(state, zone, nowMs))
        return;
    FlagTurn const turn =
        FlagStep(state, FactsOf(bot), zone, nowMs,
                 [&]() { return !bot->GetCombatManager().GetPvPCombatRefs().empty() || EnemyPlayerNear(botAI, bot); });
    if (turn.request != FlagRequest::None)
        Request(bot, turn.request == FlagRequest::Up);
    if (!turn.row)
        return;
    int64 amount = turn.seconds;
    if (turn.request != FlagRequest::Down)
    {
        ChoiceNumbers const choice = ReadChoice(botAI);
        amount = FlagNumbers(choice.value, choice.line);
    }
    EventLog::Emit(bot, EventLog::EventType::PvpFlag, turn.row, turn.reasons, amount);
}

void SetRealmFlag(Player* bot)
{
    // Asked by the character: at its login a bot may have no AI yet
    bool const persistent = BotKindRules::IsPersistentBot(BotKind::LivingWorld(), sRandomPlayerbotMgr.IsRandomBot(bot));
    if (RealmTakesWish(Enabled(), persistent))
        bot->RemovePlayerFlag(PLAYER_FLAGS_IN_PVP);
    if (RealmSetsFlag(Enabled(), persistent))
        bot->SetPvP(sWorld->IsPvPRealm());
}

bool HandleFlagCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest)
{
    while (!rest.empty() && rest.back() == ' ')
        rest.remove_suffix(1);
    Player* const bot = botAI->GetBot();
    if (rest == "test on" || rest == "willing on")
    {
        if (!Raise(botAI, rest == "test on" ? FlagReason::Test : FlagReason::Willing))
        {
            handler->SendErrorMessage(
                "FIGHT flag: {} refused: {}", bot->GetName(),
                Enabled() ? "not a persistent bot" : "world PvP is off (Playerbots.WorldPvp.Enable = 0)");
            return false;
        }
    }
    else if (rest == "test off")
        Drop(botAI, FlagReason::Test);
    else if (rest == "willing off")
        Drop(botAI, FlagReason::Willing);
    // With world PvP off there is nothing of ours to clear: the tests' fixture asks it of every bot on every server
    else if (rest == "clear")
    {
        if (Enabled())
        {
            if (bot->HasPlayerFlag(PLAYER_FLAGS_IN_PVP))
                Request(bot, false);
            botAI->pvpFlag = std::make_unique<FlagState>();
            bot->SetPvP(false);
            bot->pvpInfo.EndTimer = 0;
        }
    }
    else if (rest == "expire")
    {
        if (!bot->IsPvP() || !bot->pvpInfo.EndTimer || bot->pvpInfo.IsHostile)
        {
            handler->SendErrorMessage("FIGHT flag: {} refused: the core's timer does not run", bot->GetName());
            return false;
        }
        bot->pvpInfo.EndTimer = GameTime::GetGameTime().count() - CORE_TIMER_SECONDS;
    }
    else if (!rest.empty())
    {
        handler->SendErrorMessage("Usage: .playerbots fight flag <bot> [test|willing on|off] | clear | expire");
        return false;
    }

    FlagFacts const facts = FactsOf(bot);
    FlagState const state = botAI->pvpFlag ? *botAI->pvpFlag : FlagState();
    int64 const timerSeconds =
        facts.timer ? bot->pvpInfo.EndTimer + CORE_TIMER_SECONDS - GameTime::GetGameTime().count() : 0;
    handler->PSendSysMessage("FIGHT flag: {} reasons {} state {} wish {} flag {} timer {} s forced {} switch {}",
                             bot->GetName(), FlagReasonsText(state.reasons), FlagPhaseWord(state.phase),
                             facts.wish ? 1 : 0, facts.flagged ? 1 : 0, timerSeconds, facts.forcedGround ? 1 : 0,
                             Enabled() ? 1 : 0);
    return true;
}
}  // namespace WorldPvp
