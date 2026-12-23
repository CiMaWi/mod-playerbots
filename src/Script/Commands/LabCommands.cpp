/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <array>
#include <string>
#include <string_view>

#include "ArenaOnlyConfig.h"
#include "ArenaRecruit.h"
#include "ArenaTeamFormation.h"
#include "AuctionIndex.h"
#include "Chat.h"
#include "ChatCommandTags.h"
#include "CommandShared.h"
#include "EventLogFormat.h"
#include "LadderMgr.h"
#include "Matchmaker.h"
#include "ObjectAccessor.h"
#include "PlannerService.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotFactory.h"
#include "PlayerbotMgr.h"
#include "PvpTest.h"
#include "RandomPlayerbotFactory.h"
#include "RandomPlayerbotMgr.h"
#include "ScriptMgr.h"
#include "StrengthBuy.h"
#include "StrengthRead.h"
#include "Tactics.h"
#include "WarTest.h"
#include "WorldLog.h"
#include "WorldLogBotState.h"
#include "WorldSession.h"

using namespace Acore::ChatCommands;

class playerbots_lab_commandscript : public CommandScript
{
public:
    playerbots_lab_commandscript() : CommandScript("playerbots_lab_commandscript") {}

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable playerbotsPvpTestPlanCommandTable = {
            {"start", PvpTestMgr::HandlePlanStartCommand, SEC_GAMEMASTER, Console::Yes},
            {"status", PvpTestMgr::HandlePlanStatusCommand, SEC_GAMEMASTER, Console::Yes},
            {"stop", PvpTestMgr::HandlePlanStopCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsWarCommandTable = {
            {"start", WarTest::HandleStartCommand, SEC_GAMEMASTER, Console::Yes},
            {"break", WarTest::HandleBreakCommand, SEC_GAMEMASTER, Console::Yes},
            {"status", WarTest::HandleStatusCommand, SEC_PLAYER, Console::Yes},
            {"stop", WarTest::HandleStopCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsPvpTestCommandTable = {
            {"arena", PvpTestMgr::HandleArenaCommand, SEC_GAMEMASTER, Console::Yes},
            {"duel", PvpTestMgr::HandleDuelCommand, SEC_GAMEMASTER, Console::Yes},
            {"brawl", PvpTestMgr::HandleBrawlCommand, SEC_GAMEMASTER, Console::Yes},
            {"pillars", PvpTestMgr::HandlePillarsCommand, SEC_GAMEMASTER, Console::Yes},
            {"plan", playerbotsPvpTestPlanCommandTable},
            {"war", playerbotsWarCommandTable},
            {"status", PvpTestMgr::HandleStatusCommand, SEC_GAMEMASTER, Console::Yes},
            {"stop", PvpTestMgr::HandleStopCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsArenaCommandTable = {
            {"resetratings", HandleArenaResetRatingsCommand, SEC_GAMEMASTER, Console::Yes},
            {"teams", ArenaTeamFormation::HandleTeamsCommand, SEC_GAMEMASTER, Console::Yes},
            {"comps", ArenaTeamFormation::HandleCompsCommand, SEC_GAMEMASTER, Console::Yes},
            {"recruit", ArenaRecruit::HandleRecruitCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsLadderPoolCommandTable = {
            {"status", LadderMgr::HandlePoolStatusCommand, SEC_GAMEMASTER, Console::Yes},
            {"build", LadderMgr::HandlePoolBuildCommand, SEC_GAMEMASTER, Console::Yes},
            {"selftest", LadderMgr::HandlePoolSelftestCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsLadderMatchmakerCommandTable = {
            {"status", Matchmaker::HandleStatusCommand, SEC_GAMEMASTER, Console::Yes},
            {"candidates", Matchmaker::HandleCandidatesCommand, SEC_GAMEMASTER, Console::Yes},
            {"selftest", Matchmaker::HandleSelftestCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsLadderCommandTable = {
            {"depart", LadderMgr::HandleDepartCommand, SEC_GAMEMASTER, Console::Yes},
            {"arrive", LadderMgr::HandleArriveCommand, SEC_GAMEMASTER, Console::Yes},
            {"status", LadderMgr::HandleStatusCommand, SEC_GAMEMASTER, Console::Yes},
            {"teams", LadderMgr::HandleTeamsCommand, SEC_GAMEMASTER, Console::Yes},
            {"pin", LadderMgr::HandlePinCommand, SEC_GAMEMASTER, Console::Yes},
            {"drain", LadderMgr::HandleDrainCommand, SEC_GAMEMASTER, Console::Yes},
            {"undrain", LadderMgr::HandleUndrainCommand, SEC_GAMEMASTER, Console::Yes},
            {"pool", playerbotsLadderPoolCommandTable},
            {"matchmaker", playerbotsLadderMatchmakerCommandTable},
        };

        static ChatCommandTable playerbotsTacticsCoverCommandTable = {
            {"scan", TacticCommands::HandleCoverCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsTacticsJumpCommandTable = {
            {"scan", TacticCommands::HandleJumpScanCommand, SEC_GAMEMASTER, Console::Yes},
            {"test", TacticCommands::HandleJumpTestCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsTacticsCommandTable = {
            {"show", TacticCommands::HandleShowCommand, SEC_GAMEMASTER, Console::Yes},
            {"stats", TacticCommands::HandleStatsCommand, SEC_GAMEMASTER, Console::Yes},
            {"selftest", TacticCommands::HandleSelftestCommand, SEC_GAMEMASTER, Console::Yes},
            {"cover", playerbotsTacticsCoverCommandTable},
            {"jump", playerbotsTacticsJumpCommandTable},
        };

        static ChatCommandTable playerbotsArenaOnlyCommandTable = {
            {"status", RandomPlayerbotMgr::HandleArenaOnlyStatusCommand, SEC_GAMEMASTER, Console::Yes},
            {"selftest", RandomPlayerbotMgr::HandleArenaOnlySelftestCommand, SEC_GAMEMASTER, Console::Yes},
            {"kill", HandleArenaOnlyKillCommand, SEC_GAMEMASTER, Console::Yes},
            {"botstate", HandleArenaOnlyBotStateCommand, SEC_GAMEMASTER, Console::Yes},
            {"force", RandomPlayerbotMgr::HandleArenaOnlyForceCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsCommandTable = {
            {"carry", HandleCarryCommand, SEC_PLAYER, Console::Yes},
            {"strength", HandleStrengthCommand, SEC_PLAYER, Console::Yes},
            {"pvptest", playerbotsPvpTestCommandTable},
            {"arena", playerbotsArenaCommandTable},
            {"ladder", playerbotsLadderCommandTable},
            {"tactics", playerbotsTacticsCommandTable},
            {"arenaonly", playerbotsArenaOnlyCommandTable},
        };

        static ChatCommandTable commandTable = {
            {"playerbots", playerbotsCommandTable},
        };

        return commandTable;
    }

    // The world log's Carry row of a bot now (questing QU4): it only logs
    static bool HandleCarryCommand(ChatHandler* handler, PlayerIdentifier target)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;

        if (!WorldLog::Active() || IsSelfBot(botAI->GetBot()))
        {
            handler->SendErrorMessage("no carry row: the world log is off, or this is a selfbot");
            return false;
        }

        WorldLog::WriteCarry(botAI->GetBot(), EventLog::CARRY_ASK);
        handler->PSendSysMessage("{}: carry row written", target.GetName());
        return true;
    }

    static char const* StrengthLevelWord(Strength::PartLevel level)
    {
        switch (level)
        {
            case Strength::PartLevel::Behind:
                return "behind";
            case Strength::PartLevel::FarBehind:
                return "far behind";
            default:
                return "fine";
        }
    }

    // A bot's lag behind its level (strength SG3, StrengthRules.h): each part's lag and level, then each counted slot's
    // item level, lag and weight, and the typical upgrade's price the buy trip reads (SG7). It reads only. SG7, a
    // test's `checkpoint`: a checkpoint's strength choice is due and a plan is asked (Planner::StrengthCheckpoint); it
    // forces a planner moment, so game masters only (WPC29: `session`, the same for the session's choice only). SG8, a
    // test's `age <minutes>`: the earning under way started that
    // much earlier, so its bound passes without the wait (Planner::StrengthAge); game masters only
    static bool HandleStrengthCommand(ChatHandler* handler, PlayerIdentifier target, Optional<std::string_view> word,
                                      Optional<uint32> minutes)
    {
        bool const age = word && *word == "age";
        bool const session = word && *word == "session";
        if ((word && *word != "checkpoint" && !age && !session) || (age && !minutes))
        {
            handler->SendErrorMessage("usage: playerbots strength <bot> [checkpoint | session | age <minutes>]");
            return false;
        }
        if (word && handler->GetSession() && handler->GetSession()->GetSecurity() < SEC_GAMEMASTER)
        {
            handler->SendErrorMessage("playerbots strength <bot> checkpoint, session or age: game masters only");
            return false;
        }
        static constexpr std::array<char const*, Strength::EQUIPMENT_SLOTS> SLOT_NAMES = {
            "head", "neck",      "shoulders", "shirt",    "chest",    "waist",     "legs",
            "feet", "wrists",    "hands",     "finger 1", "finger 2", "trinket 1", "trinket 2",
            "back", "main hand", "off hand",  "ranged",   "tabard"};
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;

        Player* bot = botAI->GetBot();
        if (age)
        {
            if (!Planner::StrengthAge(botAI, static_cast<float>(*minutes)))
            {
                handler->PSendSysMessage("{}: no earning under way", target.GetName());
                return false;
            }
            handler->PSendSysMessage("{}: the earning started {} minutes earlier", target.GetName(), *minutes);
            return true;
        }
        if (session)  // profession coverage WPC29: a checkpoint's session choice only
        {
            Planner::SessionCheckpoint(botAI);
            handler->PSendSysMessage("{}: session checkpoint set, a plan asked", target.GetName());
            return true;
        }
        if (word)
        {
            Planner::StrengthCheckpoint(botAI);
            handler->PSendSysMessage("{}: strength checkpoint set, a plan asked", target.GetName());
            return true;
        }
        Strength::Reading const reading = Strength::ReadNow(bot, botAI);
        Strength::Parts const& parts = reading.parts;
        uint32 const tenths = Strength::GearTenths(parts);
        handler->PSendSysMessage(
            "{}: level {}; gear lag {}.{} over {} slots ({}); training lag {}, {} waiting ({}); "
            "riding lag {}, rank level {} ({}){}",
            target.GetName(), parts.level, tenths / 10, tenths % 10, reading.slotsCounted,
            StrengthLevelWord(Strength::LevelOf(Strength::Part::Gear, parts)), parts.trainLag, parts.trainWaiting,
            StrengthLevelWord(Strength::LevelOf(Strength::Part::Training, parts)), Strength::RidingLag(parts),
            parts.rideRankLevel, StrengthLevelWord(Strength::LevelOf(Strength::Part::Riding, parts)),
            reading.needsRead ? "" : "; training and riding unread: the upkeep index is not ready");
        std::shared_ptr<AuctionIndex::Snapshot const> const market = AuctionIndex::Current();
        handler->PSendSysMessage("  typical green upgrade for level {}: {} copper{}", parts.level,
                                 market ? Strength::TypicalGearPrice(market->items, parts.level) : 0,
                                 market ? "" : " (the market index is not published)");

        Strength::GearReading const gear = Strength::ReadGear(bot);
        for (uint8 slot = 0; slot < Strength::EQUIPMENT_SLOTS; ++slot)
        {
            Strength::SlotLag const& lag = gear.lag.slots[slot];
            if (!lag.counts)
                continue;

            Strength::Slot const& worn = gear.gear.slots[slot];
            std::string piece = "empty";
            if (slot == Strength::SLOT_OFF_HAND && gear.gear.mainHandFillsOffHand)
                piece = "the two-hander's";
            else if (worn.worn)
                piece = Acore::StringFormat("item level {}{}", worn.itemLevel,
                                            gear.scaling & (1u << slot) ? " (scales)" : "");
            handler->PSendSysMessage("  {}: {}, lag {:.1f} x{}", SLOT_NAMES[slot], piece, lag.lag, lag.weight);
        }

        return true;
    }

    // M17c.3 check of the in-place revive of a waiting bot: "kill [name]" kills the named random bot, or without a name
    // the first grouped bot that waits outside a battleground (queued first); "botstate <name>" shows its state.
    // Refused unless Playerbots.ArenaOnly.Enable is on (lab diagnostics only). Console, world thread.
    static bool HandleArenaOnlyKillCommand(ChatHandler* handler, char const* args)
    {
        if (!sPlayerbotAIConfig.ArenaOnly.Enable)
        {
            handler->PSendSysMessage("ARENAONLY kill: refused, Playerbots.ArenaOnly.Enable is off");
            return true;
        }

        std::string const name = args ? args : "";
        Player* target = nullptr;
        if (!name.empty())
        {
            target = ObjectAccessor::FindPlayerByName(name);
            if (target && !sRandomPlayerbotMgr.IsRandomBot(target))
                target = nullptr;
        }
        else
        {
            Player* fallback = nullptr;
            for (auto const& [guid, bot] : sRandomPlayerbotMgr.GetAllBots())
            {
                if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !bot->GetGroup() || bot->InBattleground() ||
                    bot->IsBeingTeleported())
                    continue;

                if (bot->InBattlegroundQueue())
                {
                    target = bot;
                    break;
                }

                if (!fallback)
                    fallback = bot;
            }

            if (!target)
                target = fallback;
        }

        if (!target || !target->IsInWorld() || !target->IsAlive() || target->InBattleground())
        {
            handler->PSendSysMessage("ARENAONLY kill: no alive random bot outside a battleground found ({})", name);
            return true;
        }

        bool const queued = target->InBattlegroundQueue();
        bool const grouped = target->GetGroup() != nullptr;
        target->KillSelf(false);
        handler->PSendSysMessage("ARENAONLY kill: bot {} killed on map {}, grouped {}, queued {}, dead {}",
                                 target->GetName(), target->GetMapId(), grouped, queued, target->isDead());
        return true;
    }

    static bool HandleArenaOnlyBotStateCommand(ChatHandler* handler, char const* args)
    {
        std::string const name = args ? args : "";
        Player* bot = name.empty() ? nullptr : ObjectAccessor::FindPlayerByName(name, false);
        if (!bot)
        {
            handler->PSendSysMessage("ARENAONLY botstate: {} not online", name);
            return true;
        }

        handler->PSendSysMessage(
            "ARENAONLY botstate: bot {} {}, health {}, map {}, in bg {}, grouped {}, queued {}, teleporting {}",
            bot->GetName(), bot->isDead() ? (bot->GetCorpse() ? "ghost" : "dead") : "alive", bot->GetHealth(),
            bot->GetMapId(), bot->InBattleground(), bot->GetGroup() != nullptr, bot->InBattlegroundQueue(),
            bot->IsBeingTeleported());
        return true;
    }

    static bool HandleArenaResetRatingsCommand(ChatHandler* handler, char const* /*args*/)
    {
        uint32 resetMembers = 0;
        uint32 const resetTeams = RandomPlayerbotFactory::ResetBotArenaTeamRatings(resetMembers);
        handler->PSendSysMessage("Reset the ratings of {} bot arena teams ({} members) to the start values.",
                                 resetTeams, resetMembers);
        return true;
    }
};

void AddPlayerbotsLabCommandscript() { new playerbots_lab_commandscript(); }
