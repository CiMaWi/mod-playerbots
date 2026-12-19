/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Loadout.h"

#include <sstream>
#include <string>
#include <vector>

#include "Chat.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotFactory.h"
#include "Playerbots.h"
#include "RandomPlayerbotMgr.h"
#include "WorldPacket.h"

namespace Loadout
{
namespace
{
constexpr uint8 GROUPS = 2;
constexpr uint32 GLYPH_LEVEL = 15;

struct Group
{
    uint32 points[3] = {0, 0, 0};
    uint32 spent = 0;
    uint32 free = 0;
    uint32 glyphs = 0;
    uint32 specNo = 0;
    int32 tree = -1;  // the tab with the most ranks, -1 without talents
};

struct Groups
{
    uint8 count = 0;
    uint8 active = 0;
    uint32 budget = 0;
    uint32 storedSpecNo = 0;
    uint32 pvpSpecNo = 0;
    Group group[GROUPS];
};

// Each group's glyphs as the client gets them: the talent info packet holds every group's six glyph slots
void ReadGlyphs(Player* bot, Groups& groups)
{
    WorldPacket data(SMSG_TALENTS_INFO, 128);
    bot->BuildPlayerTalentsInfoData(&data);
    data.read<uint32>();  // free points
    uint8 const count = data.read<uint8>();
    data.read<uint8>();  // active group
    for (uint8 g = 0; g < count && g < GROUPS; ++g)
    {
        uint8 const talents = data.read<uint8>();
        for (uint8 i = 0; i < talents; ++i)
        {
            data.read<uint32>();
            data.read<uint8>();
        }
        uint8 const slots = data.read<uint8>();
        for (uint8 i = 0; i < slots; ++i)
            if (data.read<uint16>())
                ++groups.group[g].glyphs;
    }
}

Groups Read(Player* bot)
{
    Groups groups;
    groups.count = bot->GetSpecsCount();
    groups.active = bot->GetActiveSpec();
    groups.budget = bot->CalculateTalentsPoints();
    groups.storedSpecNo = sRandomPlayerbotMgr.GetValue(bot, "specNo");
    groups.pvpSpecNo = sRandomPlayerbotMgr.GetValue(bot, "pvpSpecNo");
    for (uint8 g = 0; g < GROUPS; ++g)
    {
        Group& group = groups.group[g];
        group.spent = PlayerbotFactory::GroupTreePoints(bot, g, group.points);
        group.free = g == groups.active ? bot->GetFreeTalentPoints()
                                        : (group.spent < groups.budget ? groups.budget - group.spent : 0);
        group.specNo = PlayerbotFactory::GroupSpecNo(bot, g, false);
        for (uint32 tab = 0; tab < 3; ++tab)
            if (group.points[tab] && (group.tree < 0 || group.points[tab] > group.points[group.tree]))
                group.tree = int32(tab);
    }
    ReadGlyphs(bot, groups);
    return groups;
}

std::string SpecName(uint32 cls, uint32 specNo)
{
    if (cls >= MAX_CLASSES || specNo >= MAX_SPECNO || sPlayerbotAIConfig.PremadeSpecName[cls][specNo].empty())
        return "none";
    std::string name = sPlayerbotAIConfig.PremadeSpecName[cls][specNo];
    for (char& c : name)
        if (c == ' ')
            c = '_';
    return name;
}

std::string GroupText(uint32 cls, Group const& group)
{
    std::ostringstream out;
    out << SpecName(cls, group.specNo) << " spent=" << group.spent << " free=" << group.free
        << " tabs=" << group.points[0] << "/" << group.points[1] << "/" << group.points[2]
        << " glyphs=" << group.glyphs;
    return out.str();
}

void Show(ChatHandler* handler, Player* bot)
{
    uint32 const cls = bot->getClass();
    Groups const groups = Read(bot);
    handler->PSendSysMessage("LOADOUT show {}: class={} level={} count={} active={} g1={} g2={} pvpspec={}",
                             bot->GetName(), cls, bot->GetLevel(), groups.count, groups.active,
                             GroupText(cls, groups.group[0]), GroupText(cls, groups.group[1]), groups.pvpSpecNo);
}

void Check(ChatHandler* handler, Player* bot, uint32 wantLevel)
{
    uint32 const cls = bot->getClass();
    uint32 const level = bot->GetLevel();
    Groups const groups = Read(bot);
    std::vector<std::string> faults;
    std::vector<std::string> gaps;
    if (wantLevel && level != wantLevel)
        faults.push_back("level " + std::to_string(level) + " is not " + std::to_string(wantLevel));
    if (groups.count != GROUPS)
        faults.push_back("count " + std::to_string(groups.count));
    if (groups.active != 0)
        faults.push_back("group 2 is the active group");
    if (!groups.storedSpecNo || groups.storedSpecNo > MAX_SPECNO)
        faults.push_back("no stored spec");
    for (uint8 g = 0; g < GROUPS && groups.count == GROUPS; ++g)
    {
        Group const& group = groups.group[g];
        std::string const name = "group " + std::to_string(g + 1);
        if (group.spent > groups.budget)
            faults.push_back(name + " spent " + std::to_string(group.spent) + " above the level's points " +
                             std::to_string(groups.budget));
        else if (group.spent + group.free != groups.budget)
            faults.push_back(name + " spent " + std::to_string(group.spent) + " + free " + std::to_string(group.free) +
                             " is not the level's points " + std::to_string(groups.budget));
        if (groups.budget && !group.spent)
            faults.push_back(name + " has no talents");
        int32 const want = PlayerbotFactory::CapLinkTree(cls, group.specNo, level);
        if (group.spent && want >= 0 && group.tree != want)
        {
            std::string const why = name + " spends most in tab " + std::to_string(group.tree) + ", its premade " +
                                    SpecName(cls, group.specNo) + " in tab " + std::to_string(want);
            // Group 1 is the factory's own (a creation that keeps the talents, EquipAndSpecPersistence, still draws
            // and stores a new spec): listed as a gap, not this check's fault; group 2 follows the stored spec
            if (g == 0)
                gaps.push_back(why);
            else
                faults.push_back(why);
        }
    }
    if (level >= GLYPH_LEVEL && groups.count == GROUPS && !groups.group[1].glyphs)
        faults.push_back("group 2 has no glyphs");
    std::ostringstream out;
    out << "LOADOUT check " << bot->GetName() << ": " << (!faults.empty() ? "error" : (gaps.empty() ? "ok" : "gap"))
        << ", level " << level << " count " << uint32(groups.count) << " points " << groups.budget << " g1 "
        << GroupText(cls, groups.group[0]) << " g2 " << GroupText(cls, groups.group[1]);
    for (std::string const& fault : faults)
        out << "; " << fault;
    for (std::string const& gap : gaps)
        out << "; " << gap;
    handler->SendSysMessage(out.str());
}

void Usage(ChatHandler* handler)
{
    handler->SendErrorMessage("Usage: playerbots loadout show <bot> | check <bot> [<level>]");
}
}  // namespace

bool HandleCommand(ChatHandler* handler, char const* args)
{
    std::istringstream in(args ? args : "");
    std::string verb;
    std::string botName;
    uint32 wantLevel = 0;
    in >> verb >> botName;
    if (!(in >> wantLevel))
        wantLevel = 0;
    if (verb.empty() || botName.empty())
    {
        Usage(handler);
        return false;
    }
    Player* bot = ObjectAccessor::FindPlayerByName(botName, true);
    if (!bot || !PlayerbotsMgr::instance().GetPlayerbotAI(bot))
    {
        handler->SendErrorMessage("LOADOUT {}: error, {} is not an online bot", verb, botName);
        return false;
    }
    if (verb == "show")
        Show(handler, bot);
    else if (verb == "check")
        Check(handler, bot, wantLevel);
    else
    {
        Usage(handler);
        return false;
    }
    return true;
}
}  // namespace Loadout
