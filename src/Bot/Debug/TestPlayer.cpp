/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "TestPlayer.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <map>
#include <memory>
#include <optional>
#include <sstream>

#include "AccountMgr.h"
#include "ArenaJoins.h"
#include "ArenaTeam.h"
#include "ArenaTeamMgr.h"
#include "AssemblyMgr.h"
#include "Battleground.h"
#include "BattlegroundMgr.h"
#include "BattlegroundQueue.h"
#include "BridgeAbilities.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "CompanyRules.h"
#include "Creature.h"
#include "DatabaseEnv.h"
#include "DungeonCatalog.h"
#include "EventLog.h"
#include "Group.h"
#include "GroupMgr.h"
#include "GroupPurposeMgr.h"
#include "GuildPackets.h"
#include "LFGMgr.h"
#include "LFGPackets.h"
#include "Log.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "PetitionMgr.h"
#include "PetitionPackets.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PvpTestArenaJob.h"
#include "QuestPackets.h"
#include "RandomPlayerbotMgr.h"
#include "ScriptMgr.h"
#include "SidePlan.h"
#include "StringFormat.h"
#include "TeamActivity.h"
#include "TestPlayerConfig.h"
#include "TradeData.h"
#include "World.h"
#include "WorldPacket.h"
#include "WorldSession.h"

namespace
{
constexpr uint32 CheckIntervalMs = 500;       // route check cadence
constexpr uint32 PortIntervalMs = 1000;       // between tries to accept a battleground invite
constexpr uint32 PendingTimeoutMs = 30000;    // give up a creation or login that never completes
constexpr uint32 MaxAttemptsPerWaypoint = 3;  // re-issues of a leg that ended short before skipping the point
constexpr float ArrivalRadius = 5.0f;         // 2D distance that counts as "at the waypoint"
constexpr float TeleportDistance = 100.0f;    // farther than this from the first waypoint: teleport there
constexpr uint8 TestPlayerLevel = 20;         // mobs along the Elwynn route do not kill it

// Positions of NPCs from acore_world.creature (z + 0.5); each leg is a street or a field path, mmaps pathing
// handles the turns.
std::map<std::string, std::vector<TestPlayerWaypoint>> const Routes = {
    {"stormwind-loop",
     {
         {0, -8814.55f, 660.32f, 97.18f},   // Trade District, Auctioneer Jaxon
         {0, -8867.79f, 673.67f, 98.49f},   // Trade District, Gilded Rose (Innkeeper Allison)
         {0, -8931.23f, 605.80f, 100.11f},  // Stormwind bank, Olivia Burnside
         {0, -8845.68f, 566.49f, 95.27f},   // Trade District, Elaine Trias
         {0, -8831.75f, 596.35f, 96.26f},   // Trade District, Thurman Mullby
         {0, -8623.24f, 766.66f, 97.90f},   // Cathedral Square, Brother Kristoff
         {0, -8523.00f, 848.78f, 107.20f},  // Cathedral of Light, Archbishop Benedictus
         {0, -8577.00f, 881.70f, 107.02f},  // Cathedral of Light, Lord Grayson Shadowbreaker
     }},
    {"elwynn-questing",
     {
         {0, -9462.66f, 16.19f, 57.55f},   // Goldshire, Lion's Pride Inn (Innkeeper Farley)
         {0, -9465.52f, 74.01f, 57.28f},   // Goldshire, Marshal Dughan
         {0, -9456.65f, 87.86f, 58.93f},   // Goldshire, Smith Argus
         {0, -9552.61f, 151.45f, 59.91f},  // fields west of Goldshire
         {0, -9770.83f, 279.17f, 43.62f},  // near Fargodeep Mine
         {0, -9895.00f, 332.42f, 37.05f},  // Stonefield Farm, Ma Stonefield
         {0, -9930.05f, 499.73f, 33.02f},  // Stonefield fields, Tommy Joe Stonefield
         {0, -9944.80f, 376.16f, 35.49f},  // fields south of Stonefield Farm
         {0, -9986.97f, 156.06f, 35.34f},  // fields towards the Maclure Vineyards
         {0, -10014.00f, 37.60f, 35.75f},  // Maclure Vineyards, Maybell Maclure
         {0, -9741.90f, 31.89f, 38.75f},   // fields south of Goldshire
         {0, -9612.56f, 17.92f, 62.13f},   // road into Goldshire
     }},
};

// Places "walk" knows inside a battleground, which has no .tele places of its own (test bench VT16)
std::map<std::string, TestPlayerWaypoint> const BattlegroundPlaces = {
    {"ws-alliance-flag", {489, 1539.22f, 1481.75f, 352.46f}},
    {"ws-horde-flag", {489, 915.96f, 1433.93f, 346.19f}},
    {"ws-midfield", {489, 1227.45f, 1476.24f, 307.48f}},
};

bool Fail(ChatHandler* handler, std::string const& text)
{
    handler->SendSysMessage(text);
    handler->SetSentErrorMessage(true);
    return false;
}

bool CheckEnabled(ChatHandler* handler)
{
    if (sPlayerbotAIConfig.TestPlayer.Enable)
        return true;

    return Fail(handler, "The test player is disabled (Playerbots.TestPlayer.Enable = 0)");
}

// The races a new test player may name (warrior by default); human unless login names one
std::map<std::string, uint8> const NewCharacterRaces = {
    {"human", RACE_HUMAN},          {"dwarf", RACE_DWARF},     {"nightelf", RACE_NIGHTELF},
    {"gnome", RACE_GNOME},          {"draenei", RACE_DRAENEI}, {"orc", RACE_ORC},
    {"undead", RACE_UNDEAD_PLAYER}, {"tauren", RACE_TAUREN},   {"troll", RACE_TROLL},
};

// How often a ghost that runs back looks where it stands
constexpr uint32 RunBackStepMs = 1000;

constexpr char const* LoginUsage =
    "Usage: .playerbots testplayer login <character> [route=<name>] [race=<race name or id>] [class=<id>]";
}  // namespace

std::vector<TestPlayerWaypoint> const* TestPlayerMgr::FindRoute(std::string const& name)
{
    auto const itr = Routes.find(name);
    return itr == Routes.end() ? nullptr : &itr->second;
}

std::string TestPlayerMgr::RouteNames()
{
    std::string names;
    for (auto const& route : Routes)
        names += (names.empty() ? "" : ", ") + route.first;

    return names;
}

bool TestPlayerMgr::HandleLoginCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::istringstream in(args ? args : "");
    std::string name;
    std::string route;
    std::string token;
    uint32 race = RACE_HUMAN;
    uint32 cls = CLASS_WARRIOR;
    in >> name;
    while (in >> token)
    {
        if (token.rfind("route=", 0) == 0)
            route = token.substr(6);
        else if (token.rfind("race=", 0) == 0)
        {
            // A race by name (as LC17g's login) or by id (the login watch's test, GP38)
            auto const found = NewCharacterRaces.find(token.substr(5));
            race = found != NewCharacterRaces.end() ? static_cast<uint32>(found->second)
                                                    : static_cast<uint32>(std::strtoul(token.c_str() + 5, nullptr, 10));
        }
        else if (token.rfind("class=", 0) == 0)
            cls = static_cast<uint32>(std::strtoul(token.c_str() + 6, nullptr, 10));
        else
            return Fail(handler, LoginUsage);
    }

    if (name.empty())
        return Fail(handler, LoginUsage);

    if (race > 0xFF || cls > 0xFF || !sObjectMgr->GetPlayerInfo(race, cls))
        return Fail(handler, "No race " + std::to_string(race) + " class " + std::to_string(cls) + " character exists");

    return Instance().Login(handler, name, route, static_cast<uint8>(race), static_cast<uint8>(cls));
}

bool TestPlayerMgr::HandleRouteCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::istringstream in(rest);
    std::string route;
    in >> route;
    if (route.empty())
        return Fail(handler, "Usage: .playerbots testplayer route [as=<test player>] <name>|none (routes: " +
                                 RouteNames() + ")");

    return character->SetRoute(handler, route);
}

bool TestPlayerMgr::HandleLogoutCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    return Instance().Logout(handler, args ? args : "");
}

bool TestPlayerMgr::HandleStatusCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    TestPlayerMgr& mgr = Instance();
    if (mgr._characters.empty())
    {
        handler->SendSysMessage("No test player is logged in");
        return true;
    }

    std::string rest(args ? args : "");
    Character* character = mgr.Pick(handler, rest);
    if (!character)
        return false;

    character->Status(handler);
    if (mgr._characters.size() > 1)
    {
        std::string names;
        for (auto const& other : mgr._characters)
            names += (names.empty() ? "" : ", ") + other->Name() + (other->IsOnline() ? "" : " (loading)");

        handler->PSendSysMessage("  test players: {}", names);
    }
    return true;
}

bool TestPlayerMgr::HandleWhisperCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::istringstream in(rest);
    std::string target;
    std::string text;
    in >> target;
    std::getline(in >> std::ws, text);
    if (target.empty() || text.empty())
        return Fail(handler, "Usage: .playerbots testplayer whisper [as=<test player>] <character> <text>");

    return character->Whisper(handler, target, text);
}

bool TestPlayerMgr::HandleGameMasterCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string word(args ? args : "");
    Character* character = Instance().Pick(handler, word);
    if (!character)
        return false;

    if (word != "on" && word != "off")
        return Fail(handler, "Usage: .playerbots testplayer gm [as=<test player>] on|off");

    return character->SetGameMaster(handler, word == "on");
}

bool TestPlayerMgr::HandlePartyCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string text(args ? args : "");
    Character* character = Instance().Pick(handler, text);
    if (!character)
        return false;

    if (text.find_first_not_of(" \t\n\r\f\v") == std::string::npos)
        return Fail(handler, "Usage: .playerbots testplayer party [as=<test player>] <text>");

    return character->Party(handler, text);
}

bool TestPlayerMgr::HandleGuildChatCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string text(args ? args : "");
    Character* character = Instance().Pick(handler, text);
    if (!character)
        return false;

    if (text.find_first_not_of(" \t\n\r\f\v") == std::string::npos)
        return Fail(handler, "Usage: .playerbots testplayer guild [as=<test player>] <text>");

    return character->GuildChat(handler, text);
}

bool TestPlayerMgr::HandleBattlegroundChatCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string text(args ? args : "");
    Character* character = Instance().Pick(handler, text);
    if (!character)
        return false;

    if (text.find_first_not_of(" \t\n\r\f\v") == std::string::npos)
        return Fail(handler, "Usage: .playerbots testplayer battleground [as=<test player>] <text>");

    return character->BattlegroundChat(handler, text);
}

bool TestPlayerMgr::HandleChannelCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::size_t const colon = rest.find(':');
    std::size_t const text = colon == std::string::npos ? colon : rest.find_first_not_of(' ', colon + 1);
    if (colon == 0 || text == std::string::npos)
        return Fail(handler, "Usage: .playerbots testplayer channel [as=<test player>] <channel name>: <text>");

    return character->ChannelChat(handler, rest.substr(0, colon), rest.substr(text));
}

bool TestPlayerMgr::HandleGroupCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::istringstream in(rest);
    std::string target;
    in >> target;
    if (target.empty())
        return Fail(handler, "Usage: .playerbots testplayer group [as=<test player>] <character>|none");

    return character->GroupWith(handler, target);
}

bool TestPlayerMgr::HandleInviteCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::istringstream in(rest);
    std::string target;
    in >> target;
    if (target.empty())
        return Fail(handler, "Usage: .playerbots testplayer invite [as=<test player>] <character>");

    return character->Invite(handler, target);
}

bool TestPlayerMgr::HandleGuildInviteCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::istringstream in(rest);
    std::string target;
    in >> target;
    if (target.empty())
        return Fail(handler, "Usage: .playerbots testplayer guildinvite [as=<test player>] <character>");

    return character->GuildInvite(handler, target);
}

bool TestPlayerMgr::HandleJoinGuildCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::istringstream in(rest);
    std::string botName;
    in >> botName;
    if (botName.empty())
        return Fail(handler, "Usage: .playerbots testplayer joinguild [as=<test player>] <bot>");

    return character->JoinGuild(handler, botName);
}

bool TestPlayerMgr::HandleGuildOrderCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::istringstream in(rest);
    std::string botName;
    std::string what;
    uint32 units = 0;
    std::string item;
    in >> botName >> what >> units;
    std::getline(in >> std::ws, item);
    if ((what != "make" && what != "cancel") || !units || item.empty())
        return Fail(handler,
                    "Usage: .playerbots testplayer guildorder [as=<test player>] <bot> make|cancel <units> "
                    "<item name>");

    return character->GuildOrder(handler, botName, what == "cancel", units, item);
}

bool TestPlayerMgr::HandleGuildAcceptCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    return character && character->GuildAccept(handler);
}

bool TestPlayerMgr::HandleLeaveCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    return character && character->Leave(handler);
}

bool TestPlayerMgr::HandleDeclineCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    return character && character->Decline(handler);
}

bool TestPlayerMgr::HandleWishCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::istringstream in(rest);
    std::string botName;
    std::string word;
    in >> botName >> word;
    if (botName.empty() || (word != "hold" && word != "go"))
        return Fail(handler, "Usage: .playerbots testplayer wish [as=<test player>] <bot> hold|go");

    return character->Wish(handler, botName, word);
}

bool TestPlayerMgr::HandleLeadCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::istringstream in(rest);
    std::string botName;
    std::string who;
    in >> botName >> who;
    if (botName.empty() || (who != BridgeTexts::Acts::LEAD_WAY_ME && who != BridgeTexts::Acts::LEAD_WAY_YOU))
        return Fail(handler, "Usage: .playerbots testplayer lead [as=<test player>] <bot> me|you");

    return character->Lead(handler, botName, who);
}

bool TestPlayerMgr::HandleWalkCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::size_t const first = rest.find_first_not_of(" \t");
    if (first == std::string::npos)
        return Fail(handler, "Usage: .playerbots testplayer walk [as=<test player>] <x> <y> <z>|<place>|<character>");

    return character->Walk(handler, rest.substr(first, rest.find_last_not_of(" \t") - first + 1));
}

bool TestPlayerMgr::HandleJoinCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::istringstream in(rest);
    std::string botName;
    in >> botName;
    if (botName.empty())
        return Fail(handler, "Usage: .playerbots testplayer join [as=<test player>] <bot>");

    return character->Join(handler, botName);
}

bool TestPlayerMgr::HandleEnterCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::istringstream in(rest);
    uint32 dungeon = 0;
    if (!(in >> dungeon) || !dungeon)
        return Fail(handler, "Usage: .playerbots testplayer enter [as=<test player>] <dungeon id>");

    return character->Enter(handler, dungeon);
}

bool TestPlayerMgr::HandleExitCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    return character && character->Exit(handler);
}

bool TestPlayerMgr::HandleFinderCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    static std::map<std::string, uint8> const roles = {
        {"tank", lfg::PLAYER_ROLE_TANK}, {"healer", lfg::PLAYER_ROLE_HEALER}, {"damage", lfg::PLAYER_ROLE_DAMAGE}};
    std::istringstream in(rest);
    uint32 dungeon = 0;
    std::string role;
    std::string accept;
    in >> dungeon >> role >> accept;
    auto const chosen = roles.find(role);
    std::optional<uint32> seconds;
    if (accept.rfind("accept=", 0) == 0)
        seconds = Acore::StringTo<uint32>(accept.substr(7));
    if (!dungeon || chosen == roles.end() || (!accept.empty() && !seconds))
        return Fail(handler,
                    "Usage: .playerbots testplayer finder [as=<test player>] <dungeon id> <tank|healer|damage> "
                    "[accept=<seconds>]");

    return character->Finder(handler, dungeon, chosen->second, seconds);
}

bool TestPlayerMgr::HandleReleaseCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    return character && character->Release(handler);
}

bool TestPlayerMgr::HandleRunBackCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::istringstream in(rest);
    uint32 dungeon = 0;
    if (!(in >> dungeon) || !dungeon)
        return Fail(handler, "Usage: .playerbots testplayer runback [as=<test player>] <dungeon id>");

    return character->RunBack(handler, dungeon);
}

bool TestPlayerMgr::HandleRiseCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::istringstream in(rest);
    std::string answer;
    if (!(in >> answer) || (answer != "yes" && answer != "no"))
        return Fail(handler, "Usage: .playerbots testplayer rise [as=<test player>] yes|no");

    return character->Rise(handler, answer == "yes");
}

bool TestPlayerMgr::HandleTakeCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::istringstream in(rest);
    std::string botName;
    in >> botName;
    if (botName.empty())
        return Fail(handler, "Usage: .playerbots testplayer take [as=<test player>] <bot>");

    return character->Take(handler, botName);
}

bool TestPlayerMgr::HandleAimCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::istringstream in(rest);
    std::string botName;
    std::string aim;
    in >> botName >> aim;
    uint32 questId = 0;
    std::string dungeon;
    if (aim == "dungeon")
        std::getline(in >> std::ws, dungeon);
    else if (aim != BridgeTexts::Acts::GROUP_AIM_QUESTING)
        questId = static_cast<uint32>(std::strtoul(aim.c_str(), nullptr, 10));
    if (botName.empty() || (aim != BridgeTexts::Acts::GROUP_AIM_QUESTING && !questId && dungeon.empty()))
        return Fail(handler,
                    "Usage: .playerbots testplayer aim [as=<test player>] <bot> questing|<quest id>|"
                    "dungeon <finder id or name>");

    return character->Aim(handler, botName, questId, dungeon);
}

bool TestPlayerMgr::HandleFollowCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::istringstream in(rest);
    std::string botName;
    in >> botName;
    if (botName.empty())
        return Fail(handler, "Usage: .playerbots testplayer follow [as=<test player>] <bot>");

    return character->Follow(handler, botName);
}

bool TestPlayerMgr::HandleQuestCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::istringstream in(rest);
    uint32 questId = 0;
    if (!(in >> questId) || !questId)
        return Fail(handler, "Usage: .playerbots testplayer quest [as=<test player>] <quest id>");

    return character->TakeQuest(handler, questId);
}

bool TestPlayerMgr::HandleAcceptCommand(ChatHandler* handler, char const* args)
{
    std::string rest(args ? args : "");
    std::size_t const word = rest.find("quest");
    // "accept [as=<test player>] quest <id>": the same as the quest verb
    if (word == std::string::npos)
        return Fail(handler, "Usage: .playerbots testplayer accept [as=<test player>] quest <quest id>");

    rest.erase(word, 5);
    return HandleQuestCommand(handler, rest.c_str());
}

bool TestPlayerMgr::HandleAttackCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::size_t const first = rest.find_first_not_of(" \t");
    if (first == std::string::npos)
        return Fail(handler,
                    "Usage: .playerbots testplayer attack [as=<test player>] <character> [chase]|"
                    "creature <entry>");

    return character->Attack(handler, rest.substr(first, rest.find_last_not_of(" \t") - first + 1));
}

TestPlayerMgr::Character* TestPlayerMgr::Find(std::string const& name) const
{
    for (auto const& character : _characters)
        if (character->Name() == name)
            return character.get();

    return nullptr;
}

TestPlayerMgr::Character* TestPlayerMgr::Pick(ChatHandler* handler, std::string& args)
{
    std::size_t const start = args.find_first_not_of(' ');
    if (start == std::string::npos || args.compare(start, 3, "as=") != 0)
    {
        if (_characters.empty())
            Fail(handler, "No test player is online");

        return _characters.empty() ? nullptr : _characters.front().get();
    }

    std::size_t const end = args.find(' ', start);
    std::string name = args.substr(start + 3, end == std::string::npos ? std::string::npos : end - start - 3);
    args = end == std::string::npos ? "" : args.substr(end + 1);
    Character* character = normalizePlayerName(name) ? Find(name) : nullptr;
    if (!character)
        Fail(handler, Acore::StringFormat("No test player named {} is logged in", name));

    return character;
}

Player* TestPlayerMgr::Character::OnlinePlayer() const
{
    return _state == State::Online && _session ? _session->GetPlayer() : nullptr;
}

bool TestPlayerMgr::Character::Owns(Player const* player) const
{
    return player && _session && player->GetSession() == _session;
}

bool TestPlayerMgr::IsTestPlayer(Player const* player) const
{
    return std::any_of(_characters.begin(), _characters.end(),
                       [player](std::unique_ptr<Character> const& character) { return character->Owns(player); });
}

bool TestPlayerMgr::Character::SetGameMaster(ChatHandler* handler, bool on)
{
    if (!OnlinePlayer())
        return Fail(handler, "No test player is online");

    _session->SetSecurity(on ? SEC_GAMEMASTER : SEC_PLAYER);
    _session->InvalidateRBACData();
    handler->PSendSysMessage("Test player {} game master: {}", _name, on ? "on" : "off");
    return true;
}

bool TestPlayerMgr::Character::Whisper(ChatHandler* handler, std::string const& target, std::string const& text)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    Player* receiver = ObjectAccessor::FindPlayerByName(target);
    if (!receiver)
        return Fail(handler, Acore::StringFormat("{} is not online", target));

    // The faction's own language: the handler refuses universal from a player who is no GM
    uint32 const lang = player->GetTeamId() == TEAM_ALLIANCE ? LANG_COMMON : LANG_ORCISH;
    WorldPacket packet(CMSG_MESSAGECHAT, 4 + 4 + receiver->GetName().size() + 1 + text.size() + 1);
    packet << uint32(CHAT_MSG_WHISPER);
    packet << lang;
    packet << receiver->GetName();
    packet << text;
    _session->HandleMessagechatOpcode(packet);
    handler->PSendSysMessage("Test player {} whispered {}: {}", _name, receiver->GetName(), text);
    return true;
}

bool TestPlayerMgr::Character::Party(ChatHandler* handler, std::string const& text)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    Group* group = player->GetOriginalGroup();
    if (!group)
    {
        group = player->GetGroup();
        if (!group || group->isBGGroup())
            return Fail(handler, "The test player is in no ordinary group");
    }

    uint32 const lang = player->GetTeamId() == TEAM_ALLIANCE ? LANG_COMMON : LANG_ORCISH;
    WorldPacket packet(CMSG_MESSAGECHAT, 4 + 4 + text.size() + 1);
    packet << uint32(CHAT_MSG_PARTY);
    packet << lang;
    packet << text;
    _session->HandleMessagechatOpcode(packet);
    handler->PSendSysMessage("Test player {} sent party chat: {}", _name, text);
    return true;
}

bool TestPlayerMgr::Character::GuildChat(ChatHandler* handler, std::string const& text)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    if (!player->GetGuildId())
        return Fail(handler, "The test player is in no guild");

    uint32 const lang = player->GetTeamId() == TEAM_ALLIANCE ? LANG_COMMON : LANG_ORCISH;
    WorldPacket packet(CMSG_MESSAGECHAT, 4 + 4 + text.size() + 1);
    packet << uint32(CHAT_MSG_GUILD);
    packet << lang;
    packet << text;
    _session->HandleMessagechatOpcode(packet);
    handler->PSendSysMessage("Test player {} sent guild chat: {}", _name, text);
    return true;
}

bool TestPlayerMgr::Character::BattlegroundChat(ChatHandler* handler, std::string const& text)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    Group* group = player->GetGroup();
    if (!group || !group->isBGGroup())
        return Fail(handler, "The test player is on no side of a battleground");

    // The client sends the leader's line as its own type
    bool const leads = group->IsLeader(player->GetGUID());
    uint32 const lang = player->GetTeamId() == TEAM_ALLIANCE ? LANG_COMMON : LANG_ORCISH;
    WorldPacket packet(CMSG_MESSAGECHAT, 4 + 4 + text.size() + 1);
    packet << uint32(leads ? CHAT_MSG_BATTLEGROUND_LEADER : CHAT_MSG_BATTLEGROUND);
    packet << lang;
    packet << text;
    _session->HandleMessagechatOpcode(packet);
    handler->PSendSysMessage("Test player {} sent battleground chat{}: {}", _name, leads ? " as leader" : "", text);
    return true;
}

bool TestPlayerMgr::Character::ChannelChat(ChatHandler* handler, std::string const& channel, std::string const& text)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    // A client joins its zone's channels by itself and this session has none: join them as it would (silently, so
    // Trade outside a city says nothing). The core names each one after the zone, so no name is sent.
    for (uint32 const id : {static_cast<uint32>(ChatChannelId::GENERAL), static_cast<uint32>(ChatChannelId::TRADE),
                            static_cast<uint32>(ChatChannelId::LOCAL_DEFENSE)})
    {
        WorldPacket join(CMSG_JOIN_CHANNEL);
        join << id << uint8(1) << uint8(0) << std::string() << std::string();
        _session->HandleJoinChannel(join);
    }

    uint32 const lang = player->GetTeamId() == TEAM_ALLIANCE ? LANG_COMMON : LANG_ORCISH;
    WorldPacket packet(CMSG_MESSAGECHAT, 4 + 4 + channel.size() + 1 + text.size() + 1);
    packet << uint32(CHAT_MSG_CHANNEL);
    packet << lang;
    packet << channel;
    packet << text;
    _session->HandleMessagechatOpcode(packet);
    handler->PSendSysMessage("Test player {} sent to channel {}: {}", _name, channel, text);
    return true;
}

bool TestPlayerMgr::Character::GroupWith(ChatHandler* handler, std::string const& target)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    if (target == "none")
    {
        Group* group = player->GetGroup();
        if (!group)
            return Fail(handler, "The test player is in no group");

        group->RemoveMember(player->GetGUID());
        handler->PSendSysMessage("Test player {} left its group", _name);
        return true;
    }

    Player* member = ObjectAccessor::FindPlayerByName(target);
    if (!member || member == player)
        return Fail(handler, Acore::StringFormat("{} is not online", target));

    if (member->GetGroup() || member->InBattleground())
        return Fail(handler, Acore::StringFormat("{} is in a group or a battleground", target));

    // No invite round trip: a headless session has no client to answer one
    Group* group = player->GetGroup();
    if (!group)
    {
        group = new Group();
        if (!group->Create(player))
        {
            delete group;
            return Fail(handler, "The group could not be created");
        }

        sGroupMgr->AddGroup(group);
    }

    if (group->IsFull() || !group->AddMember(member))
        return Fail(handler, Acore::StringFormat("{} could not join the test player's group", target));

    handler->PSendSysMessage("Test player {} groups with {}", _name, member->GetName());
    LOG_INFO("playerbots", "TestPlayer: {} groups with {}", _name, member->GetName());
    return true;
}

bool TestPlayerMgr::Character::GuildInvite(ChatHandler* handler, std::string const& target)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    Player* member = ObjectAccessor::FindPlayerByName(target);
    if (!member || member == player)
        return Fail(handler, Acore::StringFormat("{} is not online", target));

    // The client's packet: the name; the core checks it and tells the test player
    WorldPacket data(CMSG_GUILD_INVITE, member->GetName().size() + 1);
    data << member->GetName();
    WorldPackets::Guild::GuildInviteByName packet(std::move(data));
    packet.Read();
    _session->HandleGuildInviteOpcode(packet);
    handler->PSendSysMessage("Test player {} invited {} into its guild", _name, member->GetName());
    LOG_INFO("playerbots", "TestPlayer: {} invited {} into its guild", _name, member->GetName());
    return true;
}

// join_guild's stand-in (guilds WGU6c): a refusal is the verb's result, said with its word, not a fault
bool TestPlayerMgr::Character::JoinGuild(ChatHandler* handler, std::string const& botName)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    Player* bot = ObjectAccessor::FindPlayerByName(botName);
    if (!bot || bot == player || !GET_PLAYERBOT_AI(bot))
        return Fail(handler, Acore::StringFormat("{} is no bot that is online", botName));

    PlayerbotBridge::Refusal const why = PlayerbotBridge::PersonGuildWord(bot, player);
    std::string end;
    if (why != PlayerbotBridge::Refusal::None)
        end = Acore::StringFormat("refused {}", PlayerbotBridge::RefusalWords(why).Word);
    else if (PlayerbotBridge::PersonGuild(bot, player) != PlayerbotBridge::Result::Applied)
        return Fail(handler, Acore::StringFormat("The core refused join_guild between {} and {}", _name, botName));
    else
        end = player->GetGuildId() ? "joined" : "invited";

    handler->PSendSysMessage("Test player {} join_guild {}: {}", _name, botName, end);
    LOG_INFO("playerbots", "TestPlayer: {} join_guild {}: {}", _name, botName, end);
    return true;
}

// guild_order's stand-in (guilds WGU6g): a refusal is the verb's result, said with its word, not a fault
bool TestPlayerMgr::Character::GuildOrder(ChatHandler* handler, std::string const& botName, bool cancel, uint32 units,
                                          std::string const& item)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    Player* bot = ObjectAccessor::FindPlayerByName(botName);
    if (!bot || bot == player || !GET_PLAYERBOT_AI(bot))
        return Fail(handler, Acore::StringFormat("{} is no bot that is online", botName));

    uint32 const entry = PlayerbotBridge::PersonOrderItem(bot, player, item);
    PlayerbotBridge::Refusal const why = entry ? PlayerbotBridge::PersonOrderAct(bot, player, entry, units, cancel)
                                               : PlayerbotBridge::Refusal::CannotMake;
    std::string const end = why != PlayerbotBridge::Refusal::None
                                ? Acore::StringFormat("refused {}", PlayerbotBridge::RefusalWords(why).Word)
                            : cancel ? "cancelled"
                                     : "ordered";

    handler->PSendSysMessage("Test player {} guildorder {}: {}", _name, botName, end);
    LOG_INFO("playerbots", "TestPlayer: {} guildorder {}: {}", _name, botName, end);
    return true;
}

bool TestPlayerMgr::Character::GuildAccept(ChatHandler* handler)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    uint32 const invited = player->GetGuildIdInvited();
    if (!invited)
        return Fail(handler, Acore::StringFormat("Test player {} holds no guild invitation", _name));

    WorldPackets::Guild::AcceptGuildInvite accept{WorldPacket(CMSG_GUILD_ACCEPT)};
    _session->HandleGuildAcceptOpcode(accept);
    if (player->GetGuildId() != invited)
        return Fail(handler, Acore::StringFormat("Test player {} could not join guild {}", _name, invited));

    handler->PSendSysMessage("Test player {} joined guild {}", _name, invited);
    LOG_INFO("playerbots", "TestPlayer: {} joined guild {}", _name, invited);
    return true;
}

bool TestPlayerMgr::Character::Invite(ChatHandler* handler, std::string const& target)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    Player* member = ObjectAccessor::FindPlayerByName(target);
    if (!member || member == player)
        return Fail(handler, Acore::StringFormat("{} is not online", target));

    // The client's packet: the name and the roles mask; the core checks it and tells the test player
    WorldPacket packet(CMSG_GROUP_INVITE, member->GetName().size() + 1 + 4);
    packet << member->GetName();
    packet << uint32(0);
    _session->HandleGroupInviteOpcode(packet);
    Group* group = player->GetGroup();
    bool const joined = group && group->IsMember(member->GetGUID());
    // A full party is the core's answer to a client too (ERR_GROUP_FULL): the verb's result, not a fault
    if (!joined && group && group->IsFull())
    {
        handler->PSendSysMessage("Test player {} invited {}: refused, the group is full", _name, member->GetName());
        LOG_INFO("playerbots", "TestPlayer: {} invited {}: refused, the group is full", _name, member->GetName());
        return true;
    }
    // A member of another group: the core refused the client (ERR_ALREADY_IN_GROUP_S) and told the invitee it was
    // invited (SMSG_GROUP_INVITE, flag 0); a random bot's plan answers that too (groups-2 GR18, invite-pair)
    Group const* const theirs = member->GetGroup();
    if (!joined && theirs && theirs != group)
    {
        handler->PSendSysMessage("Test player {} invited {}, who is in a group", _name, member->GetName());
        return true;
    }
    if (!joined && !member->GetGroupInvite())
        return Fail(handler, Acore::StringFormat("{} got no invitation", member->GetName()));

    handler->PSendSysMessage("Test player {} invited {}", _name, member->GetName());
    return true;
}

bool TestPlayerMgr::Character::Leave(ChatHandler* handler)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    if (!player->GetGroup())
        return Fail(handler, Acore::StringFormat("Test player {} is in no group", _name));

    // The client's packet is empty: the core removes the sender from its group
    WorldPacket packet(CMSG_GROUP_DISBAND, 0);
    _session->HandleGroupDisbandOpcode(packet);
    if (player->GetGroup())
        return Fail(handler, Acore::StringFormat("Test player {} could not leave its group", _name));

    handler->PSendSysMessage("Test player {} left its group", _name);
    return true;
}

// The bridge's wish rows' checks: the bot in the test player's group (not_with_you), an open wish (no_wish)
bool TestPlayerMgr::Character::Wish(ChatHandler* handler, std::string const& botName, std::string const& word)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    Player* bot = ObjectAccessor::FindPlayerByName(botName);
    Group* group = player->GetGroup();
    if (!bot || !group || !group->IsMember(bot->GetGUID()))
        return Fail(handler, Acore::StringFormat("wish refused not_with_you: {} is not in {}'s group", botName, _name));

    CompanyRules::Word const answer = word == "hold" ? CompanyRules::Word::Hold : CompanyRules::Word::Go;
    PlayerbotBridge::Refusal why = PlayerbotBridge::Refusal::None;
    if (PlayerbotBridge::PersonWish(bot, answer, why) != PlayerbotBridge::Result::Applied)
        return Fail(handler, Acore::StringFormat("wish refused {}: {} has no open wish",
                                                 PlayerbotBridge::RefusalWords(why).Word, botName));

    handler->PSendSysMessage("Test player {} answered wish_{} to {}", _name, word, botName);
    LOG_INFO("playerbots", "TestPlayer: {} answered wish_{} to {}", _name, word, botName);
    return true;
}

// The bridge row lead_way: the bot in the test player's group (not_with_you), then its own refusals
bool TestPlayerMgr::Character::Lead(ChatHandler* handler, std::string const& botName, std::string const& who)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    Player* bot = ObjectAccessor::FindPlayerByName(botName);
    Group* group = player->GetGroup();
    if (!bot || !group || !group->IsMember(bot->GetGUID()))
        return Fail(handler, Acore::StringFormat("lead refused not_with_you: {} is not in {}'s group", botName, _name));

    PlayerbotBridge::Refusal why = PlayerbotBridge::Refusal::None;
    if (PlayerbotBridge::PersonLead(bot, who == BridgeTexts::Acts::LEAD_WAY_ME, why) !=
        PlayerbotBridge::Result::Applied)
        return Fail(handler, Acore::StringFormat("Test player {} lead_way {} {}: refused {}", _name, botName, who,
                                                 PlayerbotBridge::RefusalWords(why).Word));

    handler->PSendSysMessage("Test player {} lead_way {} {}: applied", _name, botName, who);
    LOG_INFO("playerbots", "TestPlayer: {} said lead_way {} to {}", _name, who, botName);
    return true;
}

bool TestPlayerMgr::Character::Enter(ChatHandler* handler, uint32 dungeon)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    if (!player->IsInWorld() || player->IsBeingTeleported())
        return Fail(handler, Acore::StringFormat("Test player {} is being teleported; try again", _name));

    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
    DungeonCatalog::Entry const* entry = catalogue ? catalogue->Find(dungeon) : nullptr;
    AreaTrigger const* trigger = entry ? sObjectMgr->GetAreaTrigger(entry->row.trigger) : nullptr;
    if (!trigger)
        return Fail(handler, Acore::StringFormat("No dungeon {} in the catalogue", dungeon));

    // A client reports a trigger only from inside it, and the core drops any other report without a word
    if (!player->IsInAreaTriggerRadius(trigger))
        return Fail(handler, Acore::StringFormat("Test player {} does not stand in the entrance of {} (map {} {:.1f} "
                                                 "{:.1f} {:.1f}), but on map {} at {:.1f} {:.1f} {:.1f}",
                                                 _name, entry->name, trigger->map, trigger->x, trigger->y, trigger->z,
                                                 player->GetMapId(), player->GetPositionX(), player->GetPositionY(),
                                                 player->GetPositionZ()));

    // A walk or route in progress ends here: its next point lies on the map left behind
    _route = nullptr;
    _routeName.clear();
    player->GetMotionMaster()->Clear(true);
    player->StopMoving();

    WorldPacket report(CMSG_AREATRIGGER, 4);
    report << uint32(entry->row.trigger);
    _session->HandleAreaTriggerOpcode(report);
    if (!player->IsBeingTeleportedFar() || player->GetTeleportDest().GetMapId() != entry->mapId)
        return Fail(handler, Acore::StringFormat("Test player {} was not let into {}", _name, entry->name));

    handler->PSendSysMessage("Test player {} enters {} (map {})", _name, entry->name, entry->mapId);
    LOG_INFO("playerbots", "TestPlayer: {} enters {} (map {})", _name, entry->name, entry->mapId);
    return true;
}

bool TestPlayerMgr::Character::Exit(ChatHandler* handler)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    if (!player->IsInWorld() || player->IsBeingTeleported())
        return Fail(handler, Acore::StringFormat("Test player {} is being teleported; try again", _name));

    uint32 const from = player->GetMapId();
    uint32 exit = 0;
    for (auto const& [id, teleport] : sObjectMgr->GetAllAreaTriggerTeleports())
    {
        AreaTrigger const* trigger = sObjectMgr->GetAreaTrigger(id);
        MapEntry const* to = sMapStore.LookupEntry(teleport.target_mapId);
        if (trigger && trigger->map == from && to && !to->IsDungeon() && player->IsInAreaTriggerRadius(trigger))
            exit = id;
    }
    if (!player->GetMap()->IsDungeon() || !exit)
        return Fail(handler, Acore::StringFormat("Test player {} does not stand in a dungeon's exit, but on map {} at "
                                                 "{:.1f} {:.1f} {:.1f}",
                                                 _name, from, player->GetPositionX(), player->GetPositionY(),
                                                 player->GetPositionZ()));

    _route = nullptr;
    _routeName.clear();
    player->GetMotionMaster()->Clear(true);
    player->StopMoving();

    WorldPacket report(CMSG_AREATRIGGER, 4);
    report << uint32(exit);
    _session->HandleAreaTriggerOpcode(report);
    if (!player->IsBeingTeleportedFar())
        return Fail(handler, Acore::StringFormat("Test player {} was not let out of map {}", _name, from));

    uint32 const to = player->GetTeleportDest().GetMapId();
    handler->PSendSysMessage("Test player {} goes out of map {} (to map {})", _name, from, to);
    LOG_INFO("playerbots", "TestPlayer: {} goes out of map {} (to map {})", _name, from, to);
    return true;
}

bool TestPlayerMgr::Character::Finder(ChatHandler* handler, uint32 dungeon, uint8 role,
                                      std::optional<uint32> acceptSeconds)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    // As the client sends it: the roles, two flags, the dungeons, three needs, the comment
    WorldPacket raw(CMSG_LFG_JOIN, 4 + 1 + 1 + 1 + 4 + 1 + 3 + 1);
    raw << uint32(role | lfg::PLAYER_ROLE_LEADER) << uint8(0) << uint8(0);
    raw << uint8(1) << uint32(sLFGMgr->GetLFGDungeonEntry(dungeon));
    raw << uint8(3) << uint8(0) << uint8(0) << uint8(0) << std::string();
    if (!sScriptMgr->CanPacketReceive(_session, raw))
        return Fail(handler, "A script refused the finder");

    _acceptMs.reset();
    if (acceptSeconds)
        _acceptMs = *acceptSeconds * IN_MILLISECONDS;
    WorldPackets::LFG::LFGJoin join(std::move(raw));
    join.Read();
    _session->HandleLfgJoinOpcode(join);

    // The core answers a refused join by a packet alone
    Group const* group = player->GetGroup();
    lfg::LfgState const state = sLFGMgr->GetState(group ? group->GetGUID() : player->GetGUID());
    if (state != lfg::LFG_STATE_ROLECHECK && state != lfg::LFG_STATE_QUEUED && state != lfg::LFG_STATE_PROPOSAL)
        return Fail(handler, Acore::StringFormat("Test player {} was refused by the finder for dungeon {} (state {})",
                                                 _name, dungeon, static_cast<uint32>(state)));

    handler->PSendSysMessage("Test player {} joins the finder for dungeon {} (state {})", _name, dungeon,
                             static_cast<uint32>(state));
    LOG_INFO("playerbots", "TestPlayer: {} joins the finder for dungeon {} (state {})", _name, dungeon,
             static_cast<uint32>(state));
    return true;
}

bool TestPlayerMgr::Character::Release(ChatHandler* handler)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    if (player->IsAlive() || player->HasPlayerFlag(PLAYER_FLAGS_GHOST))
        return Fail(handler, Acore::StringFormat("Test player {} is no body to release", _name));

    WorldPacket packet(CMSG_REPOP_REQUEST, 1);
    packet << uint8(0);
    _session->HandleRepopRequestOpcode(packet);
    if (!player->HasPlayerFlag(PLAYER_FLAGS_GHOST))
        return Fail(handler, Acore::StringFormat("Test player {} could not release", _name));

    handler->PSendSysMessage("Test player {} released its spirit", _name);
    LOG_INFO("playerbots", "TestPlayer: {} released its spirit", _name);
    return true;
}

bool TestPlayerMgr::Character::RunBack(ChatHandler* handler, uint32 dungeon)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    if (!player->IsInWorld() || player->IsBeingTeleported())
        return Fail(handler, Acore::StringFormat("Test player {} is being teleported; try again", _name));

    if (!player->HasPlayerFlag(PLAYER_FLAGS_GHOST))
        return Fail(handler, Acore::StringFormat("Test player {} is no ghost", _name));

    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
    DungeonCatalog::Entry const* entry = catalogue ? catalogue->Find(dungeon) : nullptr;
    AreaTrigger const* trigger = entry ? sObjectMgr->GetAreaTrigger(entry->row.trigger) : nullptr;
    if (!trigger)
        return Fail(handler, Acore::StringFormat("No dungeon {} in the catalogue", dungeon));

    if (player->GetMapId() != trigger->map || player->GetCorpseLocation().GetMapId() != entry->mapId)
        return Fail(handler, Acore::StringFormat("Test player {} cannot run back to {}: its ghost is on map {}, its "
                                                 "body on map {}",
                                                 _name, entry->name, player->GetMapId(),
                                                 player->GetCorpseLocation().GetMapId()));

    _route = nullptr;
    _routeName.clear();
    _runBack = entry->row.trigger;
    _runBackTimer = 0;
    float const yards = player->GetExactDist(trigger->x, trigger->y, trigger->z);
    handler->PSendSysMessage("Test player {} runs back to {} ({:.0f} yd)", _name, entry->name, yards);
    LOG_INFO("playerbots", "TestPlayer: {} runs back to {} ({:.0f} yd)", _name, entry->name, yards);
    return true;
}

void TestPlayerMgr::Character::UpdateRunBack(Player* player, uint32 diff)
{
    AreaTrigger const* trigger = _runBack ? sObjectMgr->GetAreaTrigger(_runBack) : nullptr;
    if (!trigger || !player->HasPlayerFlag(PLAYER_FLAGS_GHOST) || player->GetMapId() != trigger->map)
    {
        _runBack = 0;
        return;
    }

    _runBackTimer = _runBackTimer > diff ? _runBackTimer - diff : 0;
    if (_runBackTimer)
        return;

    _runBackTimer = RunBackStepMs;
    if (player->IsInAreaTriggerRadius(trigger))
    {
        player->GetMotionMaster()->Clear(true);
        player->StopMoving();
        WorldPacket report(CMSG_AREATRIGGER, 4);
        report << uint32(_runBack);
        _session->HandleAreaTriggerOpcode(report);
        LOG_INFO("playerbots", "TestPlayer: {} is back at the entrance: {}", _name,
                 player->IsBeingTeleportedFar() ? "let in" : "refused, tried again");
        return;
    }

    if (player->GetMotionMaster()->GetCurrentMovementGeneratorType() != POINT_MOTION_TYPE)
        player->GetMotionMaster()->MovePoint(0, trigger->x, trigger->y, trigger->z, FORCED_MOVEMENT_NONE, 0.0f, 0.0f,
                                             true);
}

bool TestPlayerMgr::Character::Rise(ChatHandler* handler, bool yes)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    Player* raiser = nullptr;
    if (Group* group = player->GetGroup())
        for (GroupReference* ref = group->GetFirstMember(); ref && !raiser; ref = ref->next())
            if (Player* member = ref->GetSource(); member && player->isResurrectRequestedBy(member->GetGUID()))
                raiser = member;
    if (player->IsAlive() || !raiser)
        return Fail(handler, Acore::StringFormat("Test player {} rise refused no_raise: nobody offers it one", _name));

    WorldPacket packet(CMSG_RESURRECT_RESPONSE, 9);
    packet << raiser->GetGUID();
    packet << uint8(yes ? 1 : 0);
    _session->HandleResurrectResponseOpcode(packet);
    handler->PSendSysMessage("Test player {} answers the raise of {}: {}", _name, raiser->GetName(),
                             yes ? "yes" : "no");
    LOG_INFO("playerbots", "TestPlayer: {} answers the raise of {}: {}", _name, raiser->GetName(), yes ? "yes" : "no");
    return true;
}

// take_seat's stand-in (groups-2 GR19b): every answer is the verb's result, said with its word
bool TestPlayerMgr::Character::Take(ChatHandler* handler, std::string const& botName)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    Player* bot = ObjectAccessor::FindPlayerByName(botName);
    if (!bot)
        return Fail(handler, Acore::StringFormat("{} is not online", botName));

    std::string const word(AssemblyRules::SeatWord(AssemblyMgr::Instance().TakeSeat(bot, player)));
    handler->PSendSysMessage("Test player {} take_seat {}: {}", _name, botName, word);
    LOG_INFO("playerbots", "TestPlayer: {} take_seat {}: {}", _name, botName, word);
    return true;
}

// join_group's stand-in (groups-2 GR18): a refusal is the verb's result, said with its word, not a fault
bool TestPlayerMgr::Character::Join(ChatHandler* handler, std::string const& botName)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    Player* bot = ObjectAccessor::FindPlayerByName(botName);
    Group* group = bot ? bot->GetGroup() : nullptr;
    if (!group || group->IsMember(player->GetGUID()) || player->GetGroup())
        return Fail(handler, Acore::StringFormat("{} has no group to join, or {} is grouped", botName, _name));

    PlayerbotBridge::Refusal const why = PlayerbotBridge::PersonJoinWord(bot, player);
    if (why != PlayerbotBridge::Refusal::None)
    {
        char const* const word = PlayerbotBridge::RefusalWords(why).Word;
        handler->PSendSysMessage("Test player {} join_group {}: refused {}", _name, botName, word);
        LOG_INFO("playerbots", "TestPlayer: {} join_group {}: refused {}", _name, botName, word);
        return true;
    }

    Player* leader = ObjectAccessor::FindPlayer(group->GetLeaderGUID());
    if (!leader || !leader->GetSession())
        return Fail(handler, Acore::StringFormat("{}'s group has no leader online", botName));

    // The leader's invite (JoinOnce: the bot's InviteToGroupAction), then the test player's accept
    WorldPacket invite(CMSG_GROUP_INVITE, player->GetName().size() + 1 + 4);
    invite << player->GetName();
    invite << uint32(0);
    leader->GetSession()->HandleGroupInviteOpcode(invite);
    if (player->GetGroupInvite() != group)
        return Fail(handler, Acore::StringFormat("{} got no invitation from {}'s group", _name, botName));

    WorldPacket accept(CMSG_GROUP_ACCEPT, 4);
    accept << uint32(0);
    _session->HandleGroupAcceptOpcode(accept);
    if (!group->IsMember(player->GetGUID()))
        return Fail(handler, Acore::StringFormat("Test player {} could not join {}'s group", _name, botName));

    handler->PSendSysMessage("Test player {} join_group {}: joined", _name, botName);
    LOG_INFO("playerbots", "TestPlayer: {} join_group {}: joined", _name, botName);
    return true;
}

// group_aim's stand-in (groups-2 GR20): the row's group rule (the person in the bot's group), its rule
// (PlayerbotBridge::PersonAimWord) and its effect (PlayerbotBridge::PersonAim); a refusal is the verb's result, said
// with its word. A dungeon (groups-3 GC10) by its finder id or a name, looked up as the bridge does
bool TestPlayerMgr::Character::Aim(ChatHandler* handler, std::string const& botName, uint32 questId,
                                   std::string const& dungeon)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    Player* bot = ObjectAccessor::FindPlayerByName(botName);
    if (!bot)
        return Fail(handler, Acore::StringFormat("{} is not online", botName));

    Group* group = bot->GetGroup();
    PlayerbotBridge::Refusal why = PlayerbotBridge::Refusal::None;
    uint32 dungeonId = static_cast<uint32>(std::strtoul(dungeon.c_str(), nullptr, 10));
    if (!group || !group->IsMember(player->GetGUID()))
        why = PlayerbotBridge::Refusal::NotWithYou;
    else if (!dungeon.empty() && !dungeonId)
        why = PlayerbotBridge::DungeonNamed(dungeon, dungeonId);
    if (why == PlayerbotBridge::Refusal::None)
        why = PlayerbotBridge::PersonAimWord(bot, player, questId, dungeonId);
    std::string word = "applied";
    if (why != PlayerbotBridge::Refusal::None)
        word = Acore::StringFormat("refused {}", PlayerbotBridge::RefusalWords(why).Word);
    else if (PlayerbotBridge::PersonAim(bot, questId, dungeonId) != PlayerbotBridge::Result::Applied)
        word = "failed";

    std::string const aim = dungeon.empty() ? std::to_string(questId) : Acore::StringFormat("dungeon {}", dungeonId);
    handler->PSendSysMessage("Test player {} group_aim {} {}: {}", _name, botName, aim, word);
    LOG_INFO("playerbots", "TestPlayer: {} group_aim {} {}: {}", _name, botName, aim, word);
    return true;
}

// follow's stand-in (groups-2 GR20): the row's group rules (the person in the bot's group, on its map and instance)
// and its effect (PlayerbotBridge::PersonFollow); the outcome is the verb's result, said with its word
bool TestPlayerMgr::Character::Follow(ChatHandler* handler, std::string const& botName)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    Player* bot = ObjectAccessor::FindPlayerByName(botName);
    PlayerbotAI* ai = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    if (!ai)
        return Fail(handler, Acore::StringFormat("{} is not an online bot", botName));

    Group* group = bot->GetGroup();
    PlayerbotBridge::Refusal why = PlayerbotBridge::Refusal::None;
    if (!group || !group->IsMember(player->GetGUID()))
        why = PlayerbotBridge::Refusal::NotWithYou;
    else if (player->GetMapId() != bot->GetMapId() || player->GetInstanceId() != bot->GetInstanceId())
        why = PlayerbotBridge::Refusal::TooFar;

    PlayerbotBridge::Result const result = why == PlayerbotBridge::Refusal::None
                                               ? PlayerbotBridge::PersonFollow(ai, player, why)
                                               : PlayerbotBridge::Result::Rejected;
    std::string word = result == PlayerbotBridge::Result::Applied ? "applied" : "failed";
    if (why != PlayerbotBridge::Refusal::None)
        word = Acore::StringFormat("refused {}", PlayerbotBridge::RefusalWords(why).Word);

    handler->PSendSysMessage("Test player {} follow {}: {}", _name, botName, word);
    LOG_INFO("playerbots", "TestPlayer: {} follow {}: {}", _name, botName, word);
    return true;
}

bool TestPlayerMgr::Character::Decline(ChatHandler* handler)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    if (!player->GetGroupInvite())
        return Fail(handler, Acore::StringFormat("Test player {} has no pending invitation", _name));

    WorldPacket packet(CMSG_GROUP_DECLINE, 0);
    _session->HandleGroupDeclineOpcode(packet);
    if (player->GetGroupInvite())
        return Fail(handler, Acore::StringFormat("Test player {} could not decline its invitation", _name));

    handler->PSendSysMessage("Test player {} declined its invitation", _name);
    return true;
}

bool TestPlayerMgr::Character::Walk(ChatHandler* handler, std::string const& where)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    if (player->IsBeingTeleported())
        return Fail(handler, "The test player is being teleported; try again");

    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    std::istringstream in(where);
    std::string label = where;
    auto const place = BattlegroundPlaces.find(where);
    if (place != BattlegroundPlaces.end())
    {
        if (place->second.mapId != player->GetMapId())
            return Fail(handler, Acore::StringFormat("Place {} is on map {}, the test player on map {}", where,
                                                     place->second.mapId, player->GetMapId()));

        x = place->second.x;
        y = place->second.y;
        z = place->second.z;
    }
    else if (Player const* const other = ObjectAccessor::FindPlayerByName(where); other && other->IsInMap(player))
        other->GetPosition(x, y, z);
    else if (!(in >> x >> y >> z))
    {
        // A place: a .tele location of the map the test player stands on
        GameTele const* tele = sObjectMgr->GetGameTele(where);
        if (!tele)
            return Fail(handler, Acore::StringFormat("No coordinates or place named '{}'", where));

        if (tele->mapId != player->GetMapId())
            return Fail(handler, Acore::StringFormat("Place {} is on map {}, the test player on map {}", where,
                                                     tele->mapId, player->GetMapId()));

        x = tele->position_x;
        y = tele->position_y;
        z = tele->position_z;
        label = tele->name;
    }

    if (!player->IsAlive())
        return Fail(handler, Acore::StringFormat("Test player {} is dead", _name));

    // A walk leaves the route (AU42: the stage's check walks a test player that a route had parked)
    _route = nullptr;
    _routeName.clear();
    player->GetMotionMaster()->Clear(true);
    player->GetMotionMaster()->MovePoint(0, x, y, z, FORCED_MOVEMENT_NONE, 0.0f, 0.0f, true);
    handler->PSendSysMessage("Test player {} walks to {} ({:.1f} {:.1f} {:.1f})", _name, label, x, y, z);
    return true;
}

bool TestPlayerMgr::Character::TakeQuest(ChatHandler* handler, uint32 questId)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
    if (!quest)
        return Fail(handler, Acore::StringFormat("Quest {} does not exist", questId));

    if (!player->CanTakeQuest(quest, false))
        return Fail(handler, Acore::StringFormat("Test player {} cannot take quest {}", _name, questId));

    // As the client's accept would: into the log with the progress check (no giver; the log is what is asked)
    player->AddQuestAndCheckCompletion(quest, nullptr);
    if (player->GetQuestStatus(questId) == QUEST_STATUS_NONE)
        return Fail(handler, Acore::StringFormat("Test player {} did not get quest {}", _name, questId));

    handler->PSendSysMessage("Test player {} took quest {}", _name, questId);
    return true;
}

bool TestPlayerMgr::Character::Attack(ChatHandler* handler, std::string const& target)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    Unit* unit = nullptr;
    std::string name;
    bool chase = false;
    if (target.compare(0, 9, "creature ") == 0)
    {
        uint32 const entry = static_cast<uint32>(std::strtoul(target.c_str() + 9, nullptr, 10));
        unit = entry ? player->FindNearestCreature(entry, 100.0f) : nullptr;
    }
    else
    {
        name = target.substr(0, target.find(' '));
        chase = target.size() > name.size() && target.substr(name.size()) == " chase";
        unit = ObjectAccessor::FindPlayerByName(name);
    }

    if (!unit || unit == player)
        return Fail(handler, Acore::StringFormat("No unit '{}' to attack", target));

    // Select, then swing, as the client does
    WorldPacket select(CMSG_SET_SELECTION, 8);
    select << unit->GetGUID();
    _session->HandleSetSelectionOpcode(select);
    WorldPacket swing(CMSG_ATTACKSWING, 8);
    swing << unit->GetGUID();
    _session->HandleAttackSwingOpcode(swing);
    if (player->GetVictim() != unit)
        return Fail(handler, Acore::StringFormat("Test player {} could not attack {}", _name, unit->GetName()));

    // As a person at the keys keeps at its enemy
    if (chase)
    {
        player->GetMotionMaster()->Clear(true);
        player->GetMotionMaster()->MoveChase(unit);
    }
    handler->PSendSysMessage("Test player {} attacks {}", _name, unit->GetName());
    return true;
}

bool TestPlayerMgr::HandleShareCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::istringstream in(rest);
    uint32 questId = 0;
    if (!(in >> questId) || !questId)
        return Fail(handler, "Usage: .playerbots testplayer share [as=<test player>] <quest id>");

    return character->Share(handler, questId);
}

bool TestPlayerMgr::HandleTradeCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::istringstream in(rest);
    std::string word;
    uint32 copper = 0;
    in >> word;
    if (word == "offer" && in >> copper && copper)
        return character->TradeOffer(handler, copper);
    if (word.empty() || word == "offer")
        return Fail(handler, "Usage: .playerbots testplayer trade [as=<test player>] <bot>|offer <copper>");

    return character->Trade(handler, word);
}

bool TestPlayerMgr::HandleLootCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::istringstream in(rest);
    std::string word;
    in >> word;
    return character->Loot(handler, word);
}

bool TestPlayerMgr::Character::Loot(ChatHandler* handler, std::string const& word)
{
    static std::map<std::string, LootMethod> const methods = {
        {"free", FREE_FOR_ALL}, {"round", ROUND_ROBIN}, {"group", GROUP_LOOT}, {"need", NEED_BEFORE_GREED}};
    auto const method = methods.find(word);
    if (method == methods.end())
        return Fail(handler, "Usage: .playerbots testplayer loot [as=<test player>] free|round|group|need");

    Player* player = OnlinePlayer();
    Group* group = player ? player->GetGroup() : nullptr;
    if (!group)
        return Fail(handler, Acore::StringFormat("Test player {} is in no group", _name));

    WorldPacket packet(CMSG_LOOT_METHOD, 4 + 8 + 4);
    packet << uint32(method->second) << ObjectGuid::Empty << uint32(group->GetLootThreshold());
    _session->HandleLootMethodOpcode(packet);
    // The core drops a choice it does not allow (no leader, a finder group) without a word
    if (group->GetLootMethod() != method->second)
        return Fail(handler, Acore::StringFormat("Test player {} may not set the loot method", _name));

    handler->PSendSysMessage("Test player {} set the loot method {}", _name, word);
    return true;
}

bool TestPlayerMgr::Character::Share(ChatHandler* handler, uint32 questId)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    // The core drops a share it does not allow without a word
    if (!player->GetGroup() || !player->CanShareQuest(questId))
        return Fail(handler, Acore::StringFormat("Test player {} cannot share quest {}", _name, questId));

    WorldPacket raw(CMSG_PUSHQUESTTOPARTY, 4);
    raw << questId;
    // As WorldSession::Update does: the hooks (the bots' copy of the packet) see it before the handler
    if (!sScriptMgr->CanPacketReceive(_session, raw))
        return Fail(handler, "A script refused the share");

    WorldPackets::Quest::PushQuestToParty share(std::move(raw));
    share.Read();
    _session->HandlePushQuestToParty(share);
    handler->PSendSysMessage("Test player {} shared quest {}", _name, questId);
    return true;
}

bool TestPlayerMgr::Character::Trade(ChatHandler* handler, std::string const& botName)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    Player* other = ObjectAccessor::FindPlayerByName(botName);
    if (!other || other == player)
        return Fail(handler, Acore::StringFormat("{} is not online", botName));

    WorldPacket packet(CMSG_INITIATE_TRADE, 8);
    packet << other->GetGUID();
    _session->HandleInitiateTradeOpcode(packet);
    if (!player->GetTradeData())
        return Fail(handler, Acore::StringFormat("Test player {} could not ask {} to trade", _name, other->GetName()));

    handler->PSendSysMessage("Test player {} asked {} to trade", _name, other->GetName());
    return true;
}

bool TestPlayerMgr::Character::TradeOffer(ChatHandler* handler, uint32 copper)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    TradeData* mine = player->GetTradeData();
    if (!mine || !mine->IsWindowOpen())
        return Fail(handler, "The trade window is not open");

    WorldPacket gold(CMSG_SET_TRADE_GOLD, 4);
    gold << copper;
    _session->HandleSetTradeGoldOpcode(gold);

    // The accept echoes the partner's offer version, as a client does
    Player* other = mine->GetTrader();
    WorldPacket accept(CMSG_ACCEPT_TRADE, 4);
    accept << uint32(other->GetTradeData() ? other->GetTradeData()->GetServerStateIndex() : 0);
    _session->HandleAcceptTradeOpcode(accept);
    handler->PSendSysMessage("Test player {} offered {} copper to {}", _name, copper, other->GetName());
    return true;
}

bool TestPlayerMgr::HandleOrderCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::istringstream words(rest);
    return character->OrderSide(handler, words);
}

bool TestPlayerMgr::Character::OrderSide(ChatHandler* handler, std::istringstream& words)
{
    using BgSide::OrderKind;
    static std::map<std::string, OrderKind> const kinds = {{"guard", OrderKind::Guard},
                                                           {"take", OrderKind::Take},
                                                           {"help", OrderKind::Help},
                                                           {"come", OrderKind::WithMe},
                                                           {"free", OrderKind::Free}};
    std::string word;
    words >> word;
    auto const kind = kinds.find(word);
    int number = 1;
    if (!(words >> number))
    {
        number = 1;
        words.clear();
    }
    std::string place;
    std::getline(words >> std::ws, place);
    if (kind == kinds.end() || number < 1)
        return Fail(handler, "Usage: .playerbots testplayer order guard|take|help|come|free [number] [place]");

    Player* const player = OnlinePlayer();
    std::shared_ptr<SidePlan> const plan = player ? SidePlans::Of(player) : nullptr;
    if (!plan || !plan->Has(player))
        return Fail(handler, "The test player is in no battleground with a side plan");

    SidePlan::Asked const asked = plan->Ask(player, kind->second, place, number);
    handler->PSendSysMessage("order {}: {}", word,
                             asked == SidePlan::Asked::Taken     ? "applied"
                             : asked == SidePlan::Asked::NoPlace ? "refused unknown_place"
                                                                 : "refused cannot_now");
    return asked == SidePlan::Asked::Taken;
}

bool TestPlayerMgr::HandleReadyCheckCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::istringstream in(rest);
    std::string target;
    in >> target;
    return character->OpenReadyCheck(handler, target);
}

bool TestPlayerMgr::HandleReadyAnswerCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::istringstream in(args ? args : "");
    std::string target;
    in >> target;
    if (target.empty())
        return Fail(handler, "Usage: .playerbots testplayer readyanswer <character>");

    ObjectGuid const guid = sCharacterCache->GetCharacterGuidByName(target);
    std::string answer = "none";
    {
        TestPlayerMgr& mgr = Instance();
        std::lock_guard<std::mutex> lock(mgr._readyLock);
        auto const found = mgr._readyAnswers.find(guid);
        if (found != mgr._readyAnswers.end())
            answer = Acore::StringFormat("{} x {}", found->second.Count, found->second.State ? "ready" : "not ready");
    }
    handler->PSendSysMessage("READYANSWER {}: {}", target, answer);
    return true;
}

bool TestPlayerMgr::Character::OpenReadyCheck(ChatHandler* handler, std::string const& target)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    // The test player's own group, or the group of the character it names; the group's leader opens the check
    Player* member = target.empty() ? player : ObjectAccessor::FindPlayerByName(target);
    if (!member)
        return Fail(handler, Acore::StringFormat("{} is not online", target));

    Group* group = member->GetGroup();
    if (!group)
        return Fail(handler, Acore::StringFormat("{} is in no group", member->GetName()));

    Player* leader = ObjectAccessor::FindConnectedPlayer(group->GetLeaderGUID());
    if (!leader || !leader->IsInWorld() || !leader->GetSession())
        return Fail(handler, "The group's leader is not in the world");

    {
        TestPlayerMgr& mgr = Instance();
        std::lock_guard<std::mutex> lock(mgr._readyLock);
        mgr._readyOpeners.insert(leader->GetGUID());
    }
    WorldPacket request(MSG_RAID_READY_CHECK);
    leader->GetSession()->HandleRaidReadyCheckOpcode(request);
    handler->PSendSysMessage("{} opened a ready check for {} members", leader->GetName(), group->GetMembersCount());
    return true;
}

void TestPlayerMgr::OnChatSent(ObjectGuid receiver, WorldPacket const& packet)
{
    // ChatHandler::BuildChatPacket: the type, the language, the sender
    constexpr std::size_t HeadSize = sizeof(uint8) + sizeof(int32) + sizeof(uint64);
    if (packet.size() < HeadSize || packet.read<int32>(sizeof(uint8)) == LANG_ADDON)
        return;

    uint8 const type = packet.read<uint8>(0);
    char const* channel = type == CHAT_MSG_SAY                                      ? "say"
                          : type == CHAT_MSG_PARTY || type == CHAT_MSG_PARTY_LEADER ? "party"
                          : type == CHAT_MSG_WHISPER                                ? "whisper"
                          : type == CHAT_MSG_YELL                                   ? "yell"
                          : type == CHAT_MSG_GUILD                                  ? "guild"
                          : type == CHAT_MSG_CHANNEL                                ? "channel"
                          : type == CHAT_MSG_BATTLEGROUND                           ? "battleground"
                                                                                    : nullptr;
    if (!channel)
        return;

    {
        std::lock_guard<std::mutex> lock(_hearLock);
        if (!_hearers.count(receiver))
            return;
    }

    // A bot's lines only: the test player's own party line comes back to it too
    ObjectGuid const sender(packet.read<uint64>(sizeof(uint8) + sizeof(int32)));
    Player* speaker = ObjectAccessor::FindConnectedPlayer(sender);
    if (speaker && GET_PLAYERBOT_AI(speaker))
        EventLog::Emit(speaker, EventLog::EventType::Heard, channel, receiver.GetCounter(), type);
}

void TestPlayerMgr::OnProposal(ObjectGuid receiver, WorldPacket const& packet)
{
    // WorldSession::SendLfgUpdateProposal: the dungeon, the state, the proposal
    constexpr std::size_t StateAt = sizeof(uint32);
    constexpr std::size_t IdAt = StateAt + sizeof(uint8);
    if (packet.size() < IdAt + sizeof(uint32))
        return;

    std::lock_guard<std::mutex> lock(_hearLock);
    if (!_hearers.count(receiver))
        return;

    if (packet.read<uint8>(StateAt) == lfg::LFG_PROPOSAL_INITIATING)
        _proposals[receiver] = packet.read<uint32>(IdAt);
    else
        _proposals.erase(receiver);
}

void TestPlayerMgr::OnPacketSent(ObjectGuid receiver, WorldPacket const& packet)
{
    if (packet.GetOpcode() == SMSG_LFG_PROPOSAL_UPDATE)
    {
        OnProposal(receiver, packet);
        return;
    }

    if (packet.GetOpcode() == SMSG_MESSAGECHAT)
    {
        OnChatSent(receiver, packet);
        return;
    }

    // A member's answer to a leader that opened a check here: its guid and its state (1 ready)
    constexpr std::size_t ConfirmSize = sizeof(uint64) + sizeof(uint8);
    if (packet.GetOpcode() != MSG_RAID_READY_CHECK_CONFIRM || packet.size() < ConfirmSize)
        return;

    ObjectGuid const member(packet.read<uint64>(0));
    uint8 const state = packet.read<uint8>(sizeof(uint64));
    OnReadyAnswer(receiver, member, state);

    std::lock_guard<std::mutex> lock(_readyLock);
    if (_readyOpeners.count(receiver))
    {
        ReadyAnswer& answer = _readyAnswers[member];
        answer.State = state;
        ++answer.Count;
    }
}

void TestPlayerMgr::OnReadyAnswer(ObjectGuid receiver, ObjectGuid member, uint8 state)
{
    {
        std::lock_guard<std::mutex> lock(_hearLock);
        if (!_hearers.count(receiver))
            return;
    }

    // A bot's answer only, as for its chat lines
    Player* speaker = ObjectAccessor::FindConnectedPlayer(member);
    if (speaker && GET_PLAYERBOT_AI(speaker))
        EventLog::Emit(speaker, EventLog::EventType::Heard, "ready", receiver.GetCounter(), state);
}

void TestPlayerMgr::CountQuestPacket(uint16 opcode)
{
    std::atomic<uint32>& count = opcode == SMSG_QUESTUPDATE_ADD_KILL   ? _questKills
                                 : opcode == SMSG_QUESTUPDATE_ADD_ITEM ? _questItems
                                                                       : _questCompletes;
    count.fetch_add(1, std::memory_order_relaxed);
}

bool TestPlayerMgr::HandleCharterCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::istringstream in(rest);
    std::string botName;
    std::string kind;
    std::string mode;
    in >> botName >> kind >> mode;
    if (botName.empty() || (kind != "guild" && kind != "arena") || (!mode.empty() && mode != "check"))
        return Fail(handler, "Usage: .playerbots testplayer charter [as=<test player>] <bot> guild|arena [check]");

    return character->Charter(handler, botName, kind == "guild" ? GUILD_CHARTER_TYPE : ARENA_TEAM_2v2, mode == "check");
}

bool TestPlayerMgr::Character::Charter(ChatHandler* handler, std::string const& botName, uint8 type, bool check)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    Player* bot = ObjectAccessor::FindPlayerByName(botName);
    if (!bot)
        return Fail(handler, Acore::StringFormat("{} is not online", botName));

    char const* const kind = type == GUILD_CHARTER_TYPE ? "guild" : "arena";
    Petition const* petition = sPetitionMgr->GetPetitionByOwnerWithType(player->GetGUID(), type);
    if (check)
    {
        Signatures const* signatures = petition ? sPetitionMgr->GetSignature(petition->petitionGuid) : nullptr;
        bool const signedIt = signatures && signatures->signatureMap.contains(bot->GetGUID());
        std::string const reply =
            Acore::StringFormat("FIXTURE check {}: {}, {} charter of {} {}", botName, signedIt ? "ok" : "gap", kind,
                                _name, signedIt ? "signed" : "unsigned");
        LOG_INFO("playerbots", "{}", reply);
        handler->SendSysMessage(reply);
        return true;
    }

    if (petition)
        sPetitionMgr->RemovePetition(petition->petitionGuid);
    ObjectGuid const charter =
        ObjectGuid::Create<HighGuid::Item>(sObjectMgr->GetGenerator<HighGuid::Item>().Generate());
    sPetitionMgr->AddPetition(charter, player->GetGUID(), _name + kind, type, sPetitionMgr->GeneratePetitionId());

    WorldPacket packet = PetitionPackets::Offer(charter, bot->GetGUID());
    _session->HandleOfferPetitionOpcode(packet);
    handler->PSendSysMessage("Test player {} offered its {} charter to {}", _name, kind, botName);
    LOG_INFO("playerbots", "TestPlayer: {} offered its {} charter to {}", _name, kind, botName);
    return true;
}

bool TestPlayerMgr::HandleArenaQueueCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::istringstream in(rest);
    std::string partner;
    std::string mode;
    in >> partner >> mode;
    if (partner.empty() || (!mode.empty() && mode != "rated" && mode != "skirmish"))
        return Fail(handler,
                    "Usage: .playerbots testplayer arenaqueue [as=<test player>] <character>[,<character> ...] "
                    "[rated|skirmish] | leave (one, two or four characters: 2v2, 3v3, 5v5)");

    return character->ArenaQueue(handler, partner, mode != "skirmish");
}

bool TestPlayerMgr::Character::ArenaQueue(ChatHandler* handler, std::string const& partnerNames, bool rated)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    if (partnerNames == "leave")
    {
        if (player->InBattleground())
        {
            // As a client leaving by hand; the core ignores it in combat
            WorldPacket packet(CMSG_LEAVE_BATTLEFIELD, 8);
            packet << uint8(0) << uint8(0) << uint32(0) << uint16(0);
            _session->HandleBattlefieldLeaveOpcode(packet);
            if (player->InBattleground() && !player->IsBeingTeleportedFar())
                return Fail(handler, "The test player is in combat and cannot leave the match");

            handler->PSendSysMessage("Test player {} left its match", _name);
            LOG_INFO("playerbots", "TestPlayer: {} left its match", _name);
            return true;
        }

        if (!player->InBattlegroundQueue())
            return Fail(handler, "The test player is in no queue");

        std::vector<Player*> members = {player};
        if (Group* group = player->GetGroup())
            for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
                if (Player* member = ref->GetSource(); member && member != player)
                    members.push_back(member);

        for (Player* member : members)
            TeamActivity::LeaveBattlegroundQueues(member, "the test player left the queue");

        handler->PSendSysMessage("Test player {} left its queues", _name);
        LOG_INFO("playerbots", "TestPlayer: {} left its queues", _name);
        return true;
    }

    std::vector<Player*> partners;
    std::istringstream names(partnerNames);
    for (std::string name; std::getline(names, name, ',');)
    {
        Player* partner = ObjectAccessor::FindPlayerByName(name);
        if (!partner || partner == player)
            return Fail(handler, Acore::StringFormat("{} is not online", name));

        partners.push_back(partner);
    }

    uint32 const size = partners.size() + 1;
    if (size != ARENA_TEAM_2v2 && size != ARENA_TEAM_3v3 && size != ARENA_TEAM_5v5)
        return Fail(handler, "An arena group has 2, 3 or 5 members");

    if (rated)
    {
        uint8 const slot = ArenaTeam::GetSlotByType(size);
        ArenaTeam* const team = OwnArenaTeam(handler, player, size);
        if (!team)
            return false;

        for (Player* partner : partners)
            if (!team->IsMember(partner->GetGUID()) &&
                (partner->GetArenaTeamId(slot) || !team->AddMember(partner->GetGUID())))
                return Fail(handler, Acore::StringFormat("{} could not join <{}> (in another {}v{} team?)",
                                                         partner->GetName(), team->GetName(), size, size));
    }

    for (Player* partner : partners)
        if (Group* group = player->GetGroup();
            (!group || !group->IsMember(partner->GetGUID())) && !GroupWith(handler, partner->GetName()))
            return false;

    std::string const error = ArenaJoins::Instance().Join(player, size, rated);
    if (!error.empty())
        return Fail(handler, "The queue refused the group: " + error);

    handler->PSendSysMessage("Test player {} queued {} {}v{} with {}", _name, rated ? "rated" : "skirmish", size, size,
                             partnerNames);
    LOG_INFO("playerbots", "TestPlayer: {} queued {} {}v{} with {}", _name, rated ? "rated" : "skirmish", size, size,
             partnerNames);
    return true;
}

ArenaTeam* TestPlayerMgr::Character::OwnArenaTeam(ChatHandler* handler, Player* player, uint32 size)
{
    if (ArenaTeam* team = sArenaTeamMgr->GetArenaTeamById(player->GetArenaTeamId(ArenaTeam::GetSlotByType(size))))
        return team;

    std::string const name = size == ARENA_TEAM_2v2 ? "Test " + _name : Acore::StringFormat("Test{} {}", size, _name);
    if (sArenaTeamMgr->GetArenaTeamByName(name))
    {
        Fail(handler, Acore::StringFormat("An arena team named {} exists", name));
        return nullptr;
    }

    ArenaTeam* team = new ArenaTeam();
    // The colours .arena create uses
    if (!team->Create(player->GetGUID(), size, name, 4293102085, 101, 4293253939, 4, 4284049911))
    {
        delete team;
        Fail(handler, "The arena team could not be created");
        return nullptr;
    }

    sArenaTeamMgr->AddArenaTeam(team);
    handler->PSendSysMessage("Test player {} founded the {}v{} team #{} <{}>", _name, size, size, team->GetId(), name);
    return team;
}

bool TestPlayerMgr::HandleArenaInviteCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::istringstream in(rest);
    std::string botName;
    uint32 size = ARENA_TEAM_2v2;
    in >> botName;
    if (!in.eof())
        in >> size;

    if (botName.empty() || (size != ARENA_TEAM_2v2 && size != ARENA_TEAM_3v3 && size != ARENA_TEAM_5v5))
        return Fail(handler, "Usage: .playerbots testplayer arenainvite [as=<test player>] <bot> [2|3|5]");

    return character->ArenaInvite(handler, botName, size);
}

bool TestPlayerMgr::Character::ArenaInvite(ChatHandler* handler, std::string const& botName, uint32 size)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    Player* bot = ObjectAccessor::FindPlayerByName(botName);
    if (!bot || bot == player)
        return Fail(handler, Acore::StringFormat("{} is not online", botName));

    ArenaTeam* const team = OwnArenaTeam(handler, player, size);
    if (!team)
        return false;

    if (bot->GetArenaTeamIdInvited())
        return Fail(handler, Acore::StringFormat("{} still has an invitation to answer", botName));

    WorldPacket packet(CMSG_ARENA_TEAM_INVITE);
    packet << uint32(team->GetId()) << botName;
    _session->HandleArenaTeamInviteOpcode(packet);
    if (bot->GetArenaTeamIdInvited() != team->GetId())
        return Fail(handler,
                    Acore::StringFormat("The core refused the invitation of {} to <{}>", botName, team->GetName()));

    handler->PSendSysMessage("Test player {} invited {} to the {}v{} team #{}", _name, botName, size, size,
                             team->GetId());
    LOG_INFO("playerbots", "TestPlayer: {} invited {} to the {}v{} team #{}", _name, botName, size, size,
             team->GetId());
    return true;
}

void TestPlayerMgr::Character::AcceptInvites(Player* player, uint32 diff)
{
    _portTimer += diff;
    if (_portTimer < PortIntervalMs || player->InBattleground() || !player->InBattlegroundQueue())
        return;

    _portTimer = 0;
    for (uint32 i = 0; i < PLAYER_MAX_BATTLEGROUND_QUEUES; ++i)
    {
        BattlegroundQueueTypeId const queueTypeId = player->GetBattlegroundQueueTypeId(i);
        if (queueTypeId == BATTLEGROUND_QUEUE_NONE || !player->IsInvitedForBattlegroundQueueType(queueTypeId))
            continue;

        // The port names the invited instance's own type, as a client reads it from the status packet: an arena is
        // queued as "all arenas" but filed under its map, so the queue's type finds no instance (test bench VT16)
        GroupQueueInfo invite;
        if (!sBattlegroundMgr->GetBattlegroundQueue(queueTypeId).GetPlayerGroupInfoData(player->GetGUID(), &invite))
            continue;

        Battleground const* bg =
            sBattlegroundMgr->GetBattleground(invite.IsInvitedToBGInstanceGUID, BATTLEGROUND_TYPE_NONE);
        if (!bg)
            continue;

        // As a client accepting the invite (CMSG_BATTLEFIELD_PORT, action 1 = enter)
        WorldPacket packet(CMSG_BATTLEFIELD_PORT, 9);
        packet << uint8(BattlegroundMgr::BGArenaType(queueTypeId)) << uint8(0);
        packet << uint32(bg->GetBgTypeID()) << uint16(0x1F90) << uint8(1);
        _session->HandleBattleFieldPortOpcode(packet);
        // The core refuses without an answer (in combat) or takes the player out of the queue (deserter), so the log
        // says which it was
        LOG_INFO("playerbots", "TestPlayer: {} {} the invite of queue type {} (instance {}, map {})", _name,
                 player->InBattleground() ? "accepts" : "could not accept", static_cast<uint32>(queueTypeId),
                 bg->GetInstanceID(), bg->GetMapId());
        return;
    }
}

void TestPlayerMgr::Character::AcceptProposal(uint32 diff)
{
    if (!_acceptMs)
        return;

    uint32 open = 0;
    {
        TestPlayerMgr& mgr = Instance();
        std::lock_guard<std::mutex> lock(mgr._hearLock);
        if (auto const proposal = mgr._proposals.find(_guid); proposal != mgr._proposals.end())
            open = proposal->second;
    }
    if (open != _proposal)
    {
        _proposal = open;
        _proposalAge = 0;
    }
    else
        _proposalAge += diff;
    if (!_proposal || _proposalAge < *_acceptMs)
        return;

    _acceptMs.reset();
    WorldPacket answer(CMSG_LFG_PROPOSAL_RESULT, 5);
    answer << uint32(_proposal) << true;
    _session->HandleLfgProposalResultOpcode(answer);
    LOG_INFO("playerbots", "TestPlayer: {} accepts the finder's proposal {}", _name, _proposal);
}

bool TestPlayerMgr::Login(ChatHandler* handler, std::string name, std::string const& route, uint8 race, uint8 cls)
{
    if (!normalizePlayerName(name))
        return Fail(handler, "'" + name + "' is not a usable character name");

    if (Find(name))
        return Fail(handler, "Test player " + name +
                                 " is already logged in or loading; use .playerbots testplayer logout as=" + name +
                                 " first");

    std::unique_ptr<Character> character = std::make_unique<Character>();
    if (!character->Login(handler, name, route, race, cls))
        return false;

    _characters.push_back(std::move(character));
    return true;
}

bool TestPlayerMgr::Character::Login(ChatHandler* handler, std::string const& name, std::string const& route,
                                     uint8 race, uint8 cls)
{
    std::vector<TestPlayerWaypoint> const* waypoints = nullptr;
    if (!route.empty())
    {
        waypoints = FindRoute(route);
        if (!waypoints)
            return Fail(handler, "Unknown route '" + route + "' (routes: " + RouteNames() + ")");
    }

    std::string const& accountName = sPlayerbotAIConfig.TestPlayer.Account;
    uint32 const accountId = AccountMgr::GetId(accountName);
    if (!accountId)
        return Fail(handler, "Account '" + accountName + "' (Playerbots.TestPlayer.Account) does not exist");

    // The random-bot rotation logs its own accounts' characters in and out
    if (sPlayerbotAIConfig.IsInRandomAccountList(accountId))
        return Fail(handler, "Account '" + accountName + "' is a random-bot account; use a plain account");

    WorldSession* session = new WorldSession(accountId, "", 0x0, nullptr, SEC_PLAYER, EXPANSION_WRATH_OF_THE_LICH_KING,
                                             time_t(0), sWorld->GetDefaultDbcLocale(), 0, false, false, 0);

    ObjectGuid guid = sCharacterCache->GetCharacterGuidByName(name);
    bool const create = guid.IsEmpty();
    if (!create)
    {
        if (sCharacterCache->GetCharacterAccountIdByGuid(guid) != accountId)
        {
            delete session;
            return Fail(handler, "Character '" + name + "' belongs to another account than '" + accountName + "'");
        }

        if (ObjectAccessor::FindConnectedPlayer(guid))
        {
            delete session;
            return Fail(handler, "Character '" + name + "' is already online");
        }
    }
    else
    {
        if (ObjectMgr::CheckPlayerName(name, true) != CHAR_NAME_SUCCESS)
        {
            delete session;
            return Fail(handler, "'" + name + "' is not a usable character name");
        }

        // Character creation as in mod-dungeon-clear's DcTestDriver::TryProvision
        CharacterCreateInfo createInfo(name, race, cls, GENDER_MALE, 0, 0, 0, 0, 0);
        Player* player = new Player(session);
        player->GetMotionMaster()->Initialize();
        if (!player->Create(sObjectMgr->GetGenerator<HighGuid::Player>().Generate(), &createInfo))
        {
            player->CleanupsBeforeDelete();
            delete player;
            delete session;
            return Fail(handler, "Could not create character '" + name + "'");
        }

        player->setCinematic(2);  // skip the intro movie on login
        player->SetAtLoginFlag(AT_LOGIN_NONE);
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        player->SaveToDB(trans, true, false);
        sCharacterCache->AddCharacterCacheEntry(player->GetGUID(), accountId, player->GetName(), player->getGender(),
                                                player->getRace(), player->getClass(), player->GetLevel());
        guid = player->GetGUID();
        player->CleanupsBeforeDelete();
        delete player;

        // The login loads the character from the database, so it waits for the commit
        session->AddTransactionCallback(CharacterDatabase.AsyncCommitTransaction(trans))
            .AfterComplete(
                // Only this character's own session runs the callback, and the session dies with the character
                [this](bool success)
                {
                    if (_state != State::Creating)
                        return;

                    if (!success)
                    {
                        LOG_ERROR("playerbots", "TestPlayer: saving the new character {} failed", _name);
                        _failed = true;
                        return;
                    }

                    StartLoad();
                });
    }

    _session = session;
    _guid = guid;
    _name = name;
    _accountId = accountId;
    _routeName = route;
    _route = waypoints;
    _waypoint = 0;
    _attempts = 0;
    _pendingTimer = 0;
    _failed = false;
    _state = create ? State::Creating : State::Loading;
    if (!create)
        StartLoad();

    handler->PSendSysMessage("Test player {} ({}) {} on account {}{}", name, guid.ToString(),
                             create ? "is being created and logged in" : "is logging in", accountName,
                             route.empty() ? "" : ", route " + route);
    LOG_INFO("playerbots", "TestPlayer: login {} ({}) account {} route '{}'{}", name, guid.ToString(), accountName,
             route, create ? " (new character)" : "");
    return true;
}

void TestPlayerMgr::Character::StartLoad()
{
    std::shared_ptr<LoginQueryHolder> holder = std::make_shared<LoginQueryHolder>(_accountId, _guid);
    if (!holder->Initialize())
    {
        LOG_ERROR("playerbots", "TestPlayer: could not prepare the login of {}", _name);
        _failed = true;
        return;
    }

    _state = State::Loading;
    _pendingTimer = 0;
    _session->AddQueryHolderCallback(CharacterDatabase.DelayQueryHolder(holder))
        .AfterComplete([this](SQLQueryHolderBase const& queryHolder)
                       { OnLoaded(static_cast<LoginQueryHolder const&>(queryHolder)); });
}

void TestPlayerMgr::Character::OnLoaded(LoginQueryHolder const& holder)
{
    if (_state != State::Loading)
        return;

    _session->HandlePlayerLoginFromDB(holder);
    Player* player = _session->GetPlayer();
    if (!player)
    {
        LOG_ERROR("playerbots", "TestPlayer: login of {} failed", _name);
        _failed = true;
        return;
    }

    _state = State::Online;
    {
        TestPlayerMgr& mgr = TestPlayerMgr::Instance();
        std::lock_guard<std::mutex> lock(mgr._hearLock);
        mgr._hearers.insert(_guid);
    }
    // PlayerbotsPlayerScript::OnPlayerLogin skips headless sessions; this puts the test player into the real-player
    // list that AllowActive and HasPlayerNearby read. No AddPlayerbotData: the player must stay without a PlayerbotAI.
    sRandomPlayerbotMgr.OnPlayerLogin(player);

    if (player->GetLevel() < TestPlayerLevel)
    {
        player->GiveLevel(TestPlayerLevel);
        player->InitTalentForLevel();
        player->SetUInt32Value(PLAYER_XP, 0);
    }

    LOG_INFO("playerbots", "TestPlayer: {} is online on map {} zone {} ({:.1f}, {:.1f}, {:.1f})", _name,
             player->GetMapId(), player->GetZoneId(), player->GetPositionX(), player->GetPositionY(),
             player->GetPositionZ());

    if (_route)
        StartRoute(player);
}

void TestPlayerMgr::Update(uint32 diff)
{
    if (_characters.empty())
        return;

    for (auto const& character : _characters)
        character->Update(diff);

    // A failed, lost or timed-out character has reset itself; only it goes
    std::erase_if(_characters, [](std::unique_ptr<Character> const& character) { return character->IsIdle(); });
    if (_characters.empty())
        ClearReadyChecks();
}

void TestPlayerMgr::Character::Update(uint32 diff)
{
    if (_state == State::Idle)
        return;

    // Nothing else drives a headless session's async query, transaction and holder callbacks
    _session->ProcessQueryCallbacks();
    if (_failed)
    {
        Reset();
        return;
    }

    if (_state != State::Online)
    {
        _pendingTimer += diff;
        if (_pendingTimer >= PendingTimeoutMs)
        {
            LOG_ERROR("playerbots", "TestPlayer: the login of {} did not complete, giving up", _name);
            Reset();
        }
        return;
    }

    Player* player = _session->GetPlayer();
    if (!player)
    {
        LOG_ERROR("playerbots", "TestPlayer: {} lost its player object", _name);
        Reset();
        return;
    }

    if (HandleTeleport(player) || !player->IsInWorld())
        return;

    // Dead in a battleground or arena: the match decides. Dead in a dungeon: release, runback and rise do (GC17)
    MapEntry const* diedOn =
        sMapStore.LookupEntry(player->HasCorpse() ? player->GetCorpseLocation().GetMapId() : player->GetMapId());
    if (!player->IsAlive() && !player->InBattleground() && !(diedOn && diedOn->IsDungeon()))
    {
        player->ResurrectPlayer(1.0f);
        player->SpawnCorpseBones();
    }

    AcceptInvites(player, diff);
    AcceptProposal(diff);
    UpdateRunBack(player, diff);
    // The route would walk or teleport the player out of a battleground
    if (_route && !player->InBattleground())
        UpdateRoute(player, diff);
}

bool TestPlayerMgr::Character::HandleTeleport(Player* player)
{
    // No client acknowledges a teleport, so the session does it, as PlayerbotAI::HandleTeleportAck does for bots
    if (player->IsBeingTeleportedFar())
    {
        _session->HandleMoveWorldportAck();
        return true;
    }

    if (!player->IsBeingTeleportedNear())
        return false;

    Player* mover = player->m_mover ? player->m_mover->ToPlayer() : nullptr;
    if (!player->IsInWorld() || !mover)
        return true;

    WorldPacket packet(MSG_MOVE_TELEPORT_ACK, 20);
    packet << mover->GetPackGUID();
    packet << uint32(0);  // flags
    packet << uint32(0);  // time
    _session->HandleMoveTeleportAck(packet);
    return true;
}

void TestPlayerMgr::Character::StartRoute(Player* player)
{
    _waypoint = 0;
    _attempts = 0;
    _moveTimer = CheckIntervalMs;  // the next tick issues the first move
    player->GetMotionMaster()->Clear(true);
    player->StopMoving();

    TestPlayerWaypoint const& first = _route->front();
    if (player->GetMapId() != first.mapId || player->GetExactDist2d(first.x, first.y) > TeleportDistance)
        player->TeleportTo(first.mapId, first.x, first.y, first.z, player->GetOrientation());
}

void TestPlayerMgr::Character::UpdateRoute(Player* player, uint32 diff)
{
    // O(1): one waypoint index, one distance check every CheckIntervalMs
    _moveTimer += diff;
    if (_moveTimer < CheckIntervalMs)
        return;

    _moveTimer = 0;
    MotionMaster* motion = player->GetMotionMaster();
    if (motion->GetCurrentMovementGeneratorType() == POINT_MOTION_TYPE)
        return;  // still walking the leg

    TestPlayerWaypoint const* point = &(*_route)[_waypoint];
    if (player->GetMapId() != point->mapId)
    {
        StartRoute(player);
        return;
    }

    bool const arrived = player->GetExactDist2d(point->x, point->y) <= ArrivalRadius;
    if (arrived || ++_attempts > MaxAttemptsPerWaypoint)
    {
        if (!arrived)
            LOG_DEBUG("playerbots", "TestPlayer: {} skips unreachable waypoint {} of {}", _name, _waypoint, _routeName);

        _waypoint = (_waypoint + 1) % _route->size();
        _attempts = 1;
        point = &(*_route)[_waypoint];
    }

    motion->MovePoint(_waypoint, point->x, point->y, point->z, FORCED_MOVEMENT_NONE, 0.0f, 0.0f, true);
}

bool TestPlayerMgr::Character::SetRoute(ChatHandler* handler, std::string const& route)
{
    Player* player = _state == State::Online ? _session->GetPlayer() : nullptr;
    if (!player)
        return Fail(handler, "No test player is online");

    if (player->IsBeingTeleported())
        return Fail(handler, "The test player is being teleported; try again");

    if (route == "none")
    {
        _route = nullptr;
        _routeName.clear();
        player->GetMotionMaster()->Clear(true);
        player->StopMoving();
        handler->PSendSysMessage("Test player {} stopped", _name);
        return true;
    }

    std::vector<TestPlayerWaypoint> const* waypoints = FindRoute(route);
    if (!waypoints)
        return Fail(handler, "Unknown route '" + route + "' (routes: " + RouteNames() + ")");

    _route = waypoints;
    _routeName = route;
    StartRoute(player);
    handler->PSendSysMessage("Test player {} walks route {} ({} waypoints)", _name, route, waypoints->size());
    LOG_INFO("playerbots", "TestPlayer: {} walks route {}", _name, route);
    return true;
}

bool TestPlayerMgr::Logout(ChatHandler* handler, std::string args)
{
    if (_characters.empty())
        return Fail(handler, "No test player is logged in");

    // "all" logs every test player out; otherwise the one Pick names
    std::size_t const start = args.find_first_not_of(' ');
    bool const all = start != std::string::npos && args.compare(start, 3, "all") == 0;
    Character* picked = all ? nullptr : Pick(handler, args);
    if (!all && !picked)
        return false;

    for (auto const& character : _characters)
    {
        if (!all && character.get() != picked)
            continue;

        std::string const name = character->Name();
        character->Reset();
        handler->PSendSysMessage("Test player {} logged out", name);
    }

    std::erase_if(_characters, [](std::unique_ptr<Character> const& character) { return character->IsIdle(); });
    if (_characters.empty())
        ClearReadyChecks();

    return true;
}

void TestPlayerMgr::Shutdown()
{
    for (auto const& character : _characters)
        character->Reset();

    _characters.clear();
    ClearReadyChecks();
}

void TestPlayerMgr::ClearReadyChecks()
{
    std::lock_guard<std::mutex> lock(_readyLock);
    _readyAnswers.clear();
    _readyOpeners.clear();
    // The quest notice counts are the manager's: they start again with the first test player after the last one left
    _questKills = 0;
    _questItems = 0;
    _questCompletes = 0;
}

void TestPlayerMgr::Character::Reset()
{
    if (_session)
    {
        if (_session->GetPlayer())
        {
            // Fires OnPlayerBeforeLogout, which takes the player out of the real-player list again
            _session->LogoutPlayer(true);
            LOG_INFO("playerbots", "TestPlayer: {} logged out", _name);
        }

        delete _session;
    }

    {
        TestPlayerMgr& mgr = TestPlayerMgr::Instance();
        std::lock_guard<std::mutex> lock(mgr._hearLock);
        mgr._hearers.erase(_guid);
        mgr._proposals.erase(_guid);
    }

    _state = State::Idle;
    _failed = false;
    _session = nullptr;
    _guid.Clear();
    _name.clear();
    _accountId = 0;
    _pendingTimer = 0;
    _moveTimer = 0;
    _routeName.clear();
    _route = nullptr;
    _waypoint = 0;
    _attempts = 0;
    _acceptMs.reset();
    _proposal = 0;
    _proposalAge = 0;
    _runBack = 0;
    _runBackTimer = 0;
}

void TestPlayerMgr::Character::Status(ChatHandler* handler)
{
    if (_state == State::Idle)
    {
        handler->SendSysMessage("No test player is logged in");
        return;
    }

    Player* player = _state == State::Online ? _session->GetPlayer() : nullptr;
    if (!player)
    {
        handler->PSendSysMessage("Test player {} ({}) is {}", _name, _guid.ToString(),
                                 _state == State::Creating ? "being created" : "loading");
        return;
    }

    bool registered = false;
    for (Player* const realPlayer : sRandomPlayerbotMgr.GetPlayers())
    {
        if (realPlayer == player)
            registered = true;
    }

    // A console command, so a pass over the random bots is fine here
    float const radius = sPlayerbotAIConfig.ReactDistance;
    uint32 inZone = 0;
    uint32 inRadius = 0;
    uint32 active = 0;
    uint32 total = 0;
    uint32 totalActive = 0;
    // Visibility per distance band (0-100, 100-150, 150-250, 250+ yards): bots at the player's client, and bots that
    // have the player at their client and see it within their own sight range (Playerbots.BotSightRangeCap)
    std::array<uint32, 4> playerSees = {};
    std::array<uint32, 4> seePlayer = {};
    uint32 playerSeesTotal = 0;
    float farthestSeen = 0.0f;
    Player const* sampleBot = nullptr;
    for (auto itr = sRandomPlayerbotMgr.GetPlayerBotsBegin(); itr != sRandomPlayerbotMgr.GetPlayerBotsEnd(); ++itr)
    {
        Player* const bot = itr->second;
        PlayerbotAI* botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
        if (!botAI || !bot->IsInWorld())
            continue;

        bool const isActive = botAI->AllowActivity();
        ++total;
        totalActive += isActive ? 1 : 0;
        if (bot->GetMapId() != player->GetMapId())
            continue;

        float const dist = player->GetExactDist(bot);
        std::size_t const band = dist < 100.0f ? 0 : (dist < 150.0f ? 1 : (dist < 250.0f ? 2 : 3));
        if (player->HaveAtClient(bot))
        {
            ++playerSees[band];
            ++playerSeesTotal;
            farthestSeen = std::max(farthestSeen, dist);
        }
        if (bot->HaveAtClient(player) && bot->CanSeeOrDetect(player, false, true))
            ++seePlayer[band];
        if (!sampleBot)
            sampleBot = bot;

        bool const sameZone = bot->GetZoneId() == player->GetZoneId();
        bool const nearby = bot->IsWithinDistInMap(player, radius);
        if (!sameZone && !nearby)
            continue;

        inZone += sameZone ? 1 : 0;
        inRadius += nearby ? 1 : 0;
        active += isActive ? 1 : 0;
    }

    std::string const route =
        _route ? Acore::StringFormat("{} waypoint {}/{}", _routeName, _waypoint + 1, _route->size()) : "none";
    handler->PSendSysMessage(
        "Test player {} ({}) level {} map {} zone {} area {} pos {:.1f} {:.1f} {:.1f} moving {} instance {}", _name,
        _guid.ToString(), player->GetLevel(), player->GetMapId(), player->GetZoneId(), player->GetAreaId(),
        player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(),
        player->GetMotionMaster()->GetCurrentMovementGeneratorType() == POINT_MOTION_TYPE ? "yes" : "no",
        player->GetInstanceId());
    handler->PSendSysMessage("  route {}; real player {}; in real-player list {}; gm {}", route,
                             IsRealPlayer(player) ? "yes" : "no", registered ? "yes" : "no",
                             player->IsGameMaster() ? "on" : "off");
    handler->PSendSysMessage(
        "  random bots in zone {}, within {:.0f} yd {}, of these active {}; all random bots {}, active {}", inZone,
        radius, inRadius, active, total, totalActive);
    handler->PSendSysMessage(
        "  visibility: player sees {} bots (farthest {:.0f} yd; 0-100 {}, 100-150 {}, 150-250 {}, "
        "250+ {}); bots that see the player: 0-100 {}, 100-150 {}, 150-250 {}, 250+ {}",
        playerSeesTotal, farthestSeen, playerSees[0], playerSees[1], playerSees[2], playerSees[3], seePlayer[0],
        seePlayer[1], seePlayer[2], seePlayer[3]);
    std::string botSight = "none";
    if (sampleBot)
    {
        Optional<float> const cap = sampleBot->GetSightRangeCap();
        botSight = Acore::StringFormat("{} {:.0f} (cap {})", sampleBot->GetName(), sampleBot->GetSightRange(),
                                       cap ? Acore::StringFormat("{:.0f}", *cap) : std::string("off"));
    }
    handler->PSendSysMessage("  sight range: player {:.0f}, bot {}", player->GetSightRange(), botSight);
    handler->PSendSysMessage("  quest notices: kill {}, item {}, complete {}", Instance()._questKills.load(),
                             Instance()._questItems.load(), Instance()._questCompletes.load());
}

bool TestPlayerMgr::HandleBattlegroundQueueCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    if (!character)
        return false;

    std::istringstream in(rest);
    std::string map;
    std::string group;
    in >> map >> group;
    ForcedGround const* const ground = FindForcedGround(map);
    if (!ground || (!group.empty() && group != "group"))
        return Fail(handler,
                    "Usage: .playerbots testplayer battlegroundqueue [as=<test player>] ws|ab|av|ey|sa|ic [group]");

    return character->BattlegroundQueue(handler, ground->Type, !group.empty());
}

// As the client's battleground window asks for the first match that has room
bool TestPlayerMgr::Character::BattlegroundQueue(ChatHandler* handler, uint32 type, bool asGroup)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    WorldPacket packet(CMSG_BATTLEMASTER_JOIN, 8 + 4 + 4 + 1);
    packet << player->GetGUID() << type << uint32(0) << uint8(asGroup);
    _session->HandleBattlemasterJoinOpcode(packet);
    if (!player->InBattlegroundQueueForBattlegroundQueueType(
            BattlegroundMgr::BGQueueTypeId(static_cast<BattlegroundTypeId>(type), 0)))
        return Fail(handler, "The queue refused the test player");

    handler->PSendSysMessage("Test player {} queued for battleground {}", _name, type);
    LOG_INFO("playerbots", "TestPlayer: {} queued for battleground {}", _name, type);
    return true;
}
