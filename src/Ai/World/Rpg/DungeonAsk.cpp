/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "DungeonAsk.h"

#include <memory>
#include <sstream>
#include <utility>
#include <vector>

#include "AiFactory.h"
#include "AssemblyConfig.h"
#include "AssemblyDesk.h"
#include "AssemblyMgr.h"
#include "AssemblyRules.h"
#include "Chat.h"
#include "DungeonCatalog.h"
#include "DungeonCatalogRules.h"
#include "DungeonWishRules.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "ThreadCheck.h"
#include "TravelMgr.h"

namespace
{
// The bot's order for the dungeon: the party in its band around the bot's own role, the given steps, the meeting place
// for its faction, the family's deadline (seconds 0). Empty on success, else why not
std::string OrderOf(Player* bot, uint32 dungeon, AssemblyRules::WantOrder& order,
                    uint8 steps = AssemblyRules::STEP_MASK)
{
    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
    DungeonCatalog::Entry const* const entry = catalogue ? catalogue->Find(dungeon) : nullptr;
    if (!entry)
        return "no such dungeon in the catalogue";

    DungeonCatalog::Team const team =
        bot->GetTeamId() == TEAM_HORDE ? DungeonCatalog::Team::Horde : DungeonCatalog::Team::Alliance;
    DungeonCatalog::Meeting const meeting = DungeonAsk::MeetingFor(bot, *entry);
    // The needs read the band only; the tier and the walk do not change them
    DungeonWish::Dungeon const wish = DungeonCatalog::ToWish(*entry, team, true, 0.0f);
    order.kind = AssemblyRules::Kind::Dungeon;
    AssemblyRules::Request needs = DungeonWish::RequestOf(DungeonAsk::SpecRoles(bot), wish);
    needs.steps = steps;
    order.needs = AssemblyRules::FormatNeeds(needs);
    order.map = meeting.mapId;
    order.x = meeting.x;
    order.y = meeting.y;
    order.z = meeting.z;
    order.seconds = 0;
    order.target = dungeon;
    return "";
}
}  // namespace

namespace DungeonAsk
{
uint8 SpecRoles(Player* bot)
{
    if (PlayerbotAI::IsTank(bot, true))
        return AssemblyRules::RoleBit(AssemblyRules::Role::Tank);
    if (PlayerbotAI::IsHeal(bot, true))
        return AssemblyRules::RoleBit(AssemblyRules::Role::Healer);
    return AssemblyRules::RoleBit(AssemblyRules::Role::Damage);
}

Planner::QuestGroupRules::Seat SeatOf(Player* bot)
{
    return {static_cast<uint8>(bot->getClass()), static_cast<uint8>(AiFactory::GetPlayerSpecTab(bot) + 1),
            PlayerbotAI::IsHeal(bot, true)};
}

Planner::QuestGroupRules::Seat SeatSeenBy(Player* bot, Player const* reader)
{
    // map chunks MC29: a member within the reader's reach (ReachRule): on its map, and near inside a chunk task
    if (!reader || ReachRule::InReach(reader, bot))
        return SeatOf(bot);
    return {static_cast<uint8>(bot->getClass()), 0, false};
}

DungeonCatalog::Meeting MeetingFor(Player* bot, DungeonCatalog::Entry const& entry)
{
    DungeonCatalog::Team const team =
        bot->GetTeamId() == TEAM_HORDE ? DungeonCatalog::Team::Horde : DungeonCatalog::Team::Alliance;
    std::vector<DungeonCatalog::Meeting> capitals;
    if (entry.ReachOf(team) == DungeonCatalog::Reach::Finder)
        for (WorldLocation const& spot : sTravelMgr.CapitalSpots(bot->GetTeamId()))
            capitals.push_back({spot.GetMapId(), spot.GetPositionX(), spot.GetPositionY(), spot.GetPositionZ()});
    return DungeonCatalog::MeetingOf(entry, team, capitals,
                                     {bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()});
}

std::string Request(Player* bot, uint32 dungeon, std::string const& reason, Figures const& figures)
{
    AssemblyMgr::QueuedWant want;
    want.asker = bot->GetGUID().GetCounter();
    std::string const wrong = OrderOf(bot, dungeon, want.order);
    if (!wrong.empty())
        return wrong;

    want.reason = reason;
    want.worth = figures.worth;
    want.quests = figures.quests;
    want.minutes = figures.minutes;
    AssemblyMgr::Instance().PushWant(std::move(want));
    return "";
}

std::string AskFor(Player* asker, uint32 dungeon, std::vector<uint32> only)
{
    PLAYERBOT_CHECK_WORLD_THREAD("DungeonAsk::AskFor");
    AssemblyMgr::QueuedWant want;
    want.asker = asker->GetGUID().GetCounter();
    want.reason = REASON_MEETING;
    // The guild step alone: it reads the whole who snapshot by the asker's guild, so it reaches every listed member
    std::string const wrong = OrderOf(asker, dungeon, want.order, AssemblyRules::StepBit(AssemblyRules::Step::Guild));
    if (!wrong.empty())
        return wrong;

    want.order.only = std::move(only);
    return AssemblyMgr::Instance().Ask(asker, want);
}

std::string AskForRaid(Player* asker, DungeonCatalog::Entry const& raid, std::vector<uint32> only)
{
    PLAYERBOT_CHECK_WORLD_THREAD("DungeonAsk::AskForRaid");
    DungeonCatalog::Meeting const meeting = MeetingFor(asker, raid);
    AssemblyMgr::QueuedWant want;
    want.asker = asker->GetGUID().GetCounter();
    want.reason = REASON_MEETING;
    want.order = AssemblyRules::RaidWant(raid.row.id, meeting.mapId, meeting.x, meeting.y, meeting.z);
    want.order.only = std::move(only);
    return AssemblyMgr::Instance().Ask(asker, want);
}

bool HandleWantCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("DungeonAsk::HandleWantCommand");
    std::istringstream words(args ? args : "");
    std::string name;
    uint32 dungeon = 0;
    if (!(words >> name >> dungeon))
    {
        handler->SendErrorMessage("DUNGEON want: wants <bot> <catalogue id>");
        return false;
    }

    Player* bot = ObjectAccessor::FindPlayerByName(name);
    if (!bot || !GET_PLAYERBOT_AI(bot))
    {
        handler->SendErrorMessage("DUNGEON want {}: refused, not an online bot", name);
        return false;
    }

    AssemblyMgr::QueuedWant want;
    want.asker = bot->GetGUID().GetCounter();
    want.reason = REASON_CONSOLE;
    std::string const wrong = OrderOf(bot, dungeon, want.order);
    if (!wrong.empty())
    {
        handler->SendErrorMessage("DUNGEON want {} {}: refused, {}", bot->GetName(), dungeon, wrong);
        return false;
    }

    std::string const refused = AssemblyMgr::Instance().Ask(bot, want);
    if (!refused.empty())
    {
        handler->SendErrorMessage("DUNGEON want {} {}: refused, {}", bot->GetName(), dungeon, refused);
        return false;
    }

    handler->PSendSysMessage("DUNGEON want {} {}: asked, {}, meeting at map {} ({:.1f}, {:.1f}, {:.1f})",
                             bot->GetName(), dungeon, want.order.needs, want.order.map, want.order.x, want.order.y,
                             want.order.z);
    return true;
}
}  // namespace DungeonAsk
