/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Loadout.h"

#include <array>
#include <cstdlib>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "Battleground.h"
#include "BotStores.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "LabCopies.h"
#include "LoadoutRules.h"
#include "LoadoutStore.h"
#include "LoadoutStoreRules.h"
#include "LoadoutSwap.h"
#include "Map.h"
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
            // Group 1 is the factory's own (a bot made before WLO2, whose creation kept its talents but drew and stored
            // a new spec): listed as a gap, not this check's fault; group 2 follows the stored spec
            if (g == 0)
                gaps.push_back(why);
            else
                faults.push_back(why);
        }
    }
    // WLO3: both groups without glyphs at the level is the glyph pick's gap (no glyph of the class and spec at it)
    if (level >= GLYPH_LEVEL && groups.count == GROUPS && !groups.group[1].glyphs && groups.group[0].glyphs)
        faults.push_back("group 2 has no glyphs");
    else if (level >= GLYPH_LEVEL && groups.count == GROUPS && !groups.group[1].glyphs)
        gaps.push_back("no group has glyphs");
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

// The talent spells a group holds (spell id and rank), to tell a group the rule kept from one it changed
std::set<uint32> GroupTalents(Player* bot, uint8 group)
{
    std::set<uint32> talents;
    for (auto const& [spellId, talent] : bot->GetTalentMap())
        if (talent->State != PLAYERSPELL_REMOVED && talent->IsInSpec(group))
            talents.insert(spellId);
    return talents;
}

std::string StepName(LoadoutRules::GroupReset const& reset)
{
    switch (reset.step)
    {
        case LoadoutRules::GroupStep::Stamp:
            return "stamp";
        case LoadoutRules::GroupStep::Reset:
            return LoadoutRules::ReasonName(reset.reason);
        default:
            return "keep";
    }
}

// stamp <bot> <1|2> cap <n>: the group's stamp with another cap (a bot stamped under an older tier)
void PlantStamp(ChatHandler* handler, Player* bot, std::vector<std::string> const& rest)
{
    uint32 const group = rest.size() > 0 ? uint32(std::atoi(rest[0].c_str())) : 0;
    if (group < 1 || group > GROUPS || rest.size() < 3 || rest[1] != "cap")
    {
        handler->SendErrorMessage("LOADOUT stamp {}: error, usage stamp <bot> <1|2> cap <n>", bot->GetName());
        return;
    }
    uint32 const botId = bot->GetGUID().GetCounter();
    char const* const event = LoadoutRules::StampEvent[group - 1];
    LoadoutRules::Stamp stamp = LoadoutRules::UnpackStamp(sRandomPlayerbotMgr.GetValue(botId, event));
    if (!stamp.spec)
        stamp = PlayerbotFactory::BuildStamp(bot, PlayerbotFactory::GroupSpecNo(bot, uint8(group - 1), false));
    stamp.cap = uint32(std::atoi(rest[2].c_str()));
    sRandomPlayerbotMgr.SetValue(botId, event, LoadoutRules::PackStamp(stamp));
    handler->PSendSysMessage("LOADOUT stamp {}: g{} spec {} cap {} link {}", bot->GetName(), group, stamp.spec,
                             stamp.cap, stamp.link);
}

// pvpspec <bot> <n>|other: the stored pvpSpecNo (1-based) as a fixture sets it; other: the next premade of the class
// after the current one, a "pvp" one first
void SetPvpSpec(ChatHandler* handler, Player* bot, std::vector<std::string> const& rest)
{
    uint32 const cls = bot->getClass();
    uint32 const old = sRandomPlayerbotMgr.GetValue(bot, "pvpSpecNo");
    uint32 want = 0;
    if (!rest.empty() && rest[0] == "other")
    {
        uint32 anyOther = 0;
        for (uint32 step = 1; step <= MAX_SPECNO && !want; ++step)
        {
            uint32 const index = (old + step - 1) % MAX_SPECNO;  // 0-based, starting after the current
            std::string const& name = sPlayerbotAIConfig.PremadeSpecName[cls][index];
            if (name.empty() || index + 1 == old)
                continue;
            if (LoadoutRules::IsPvpName(name))
                want = index + 1;
            else if (!anyOther)
                anyOther = index + 1;
        }
        if (!want)
            want = anyOther;
    }
    else if (!rest.empty())
        want = uint32(std::atoi(rest[0].c_str()));
    if (!want || want > MAX_SPECNO || sPlayerbotAIConfig.PremadeSpecName[cls][want - 1].empty())
    {
        handler->SendErrorMessage("LOADOUT pvpspec {}: error, no premade for '{}'", bot->GetName(),
                                  rest.empty() ? "" : rest[0]);
        return;
    }
    sRandomPlayerbotMgr.SetValue(bot, "pvpSpecNo", want);
    handler->PSendSysMessage("LOADOUT pvpspec {}: {} -> {} {}", bot->GetName(), old, want, SpecName(cls, want - 1));
}

// reset <bot> [<g1> <g2>]: the check the login runs (PlayerbotFactory::CheckTalentGroups); with the steps a case wants
// (keep|stamp|era|build|pairing), an error when another step was taken or a kept group's talents changed
void Reset(ChatHandler* handler, Player* bot, std::vector<std::string> const& rest)
{
    std::set<uint32> const before[GROUPS] = {GroupTalents(bot, 0), GroupTalents(bot, 1)};
    PlayerbotFactory factory(bot, bot->GetLevel());
    std::array<LoadoutRules::GroupReset, 2> const steps = factory.CheckTalentGroups();
    std::vector<std::string> faults;
    for (uint8 g = 0; g < GROUPS; ++g)
    {
        std::string const got = StepName(steps[g]);
        if (rest.size() > g && rest[g] != got)
            faults.push_back("g" + std::to_string(g + 1) + " " + got + " is not " + rest[g]);
        if (steps[g].step != LoadoutRules::GroupStep::Reset && GroupTalents(bot, g) != before[g])
            faults.push_back("g" + std::to_string(g + 1) + " was not reset but its talents changed");
    }
    std::ostringstream out;
    out << "LOADOUT check " << bot->GetName() << ": " << (faults.empty() ? "ok" : "error")
        << ", reset g1=" << StepName(steps[0]) << " g2=" << StepName(steps[1]);
    for (std::string const& fault : faults)
        out << "; " << fault;
    handler->SendSysMessage(out.str());
}

// rank <bot>: every ranked spell the active group's talents teach at the highest rank a class trainer teaches at the
// bot's level; gap when its talents teach none
void Rank(ChatHandler* handler, Player* bot)
{
    PlayerbotFactory factory(bot, bot->GetLevel());
    std::vector<std::pair<uint32, uint32>> const ranks = factory.TalentSpellTopRanks();
    std::ostringstream held;
    std::vector<std::string> missing;
    for (auto const& [first, top] : ranks)
    {
        held << " " << first << ":" << top;
        if (!bot->HasSpell(top))
            missing.push_back("spell " + std::to_string(first) + " lacks rank " + std::to_string(top));
    }
    std::ostringstream out;
    out << "LOADOUT check " << bot->GetName() << ": " << (!missing.empty() ? "error" : (ranks.empty() ? "gap" : "ok"))
        << ", ranks level " << uint32(bot->GetLevel()) << " " << (ranks.size() - missing.size()) << "/" << ranks.size()
        << held.str();
    for (std::string const& fault : missing)
        out << "; " << fault;
    handler->SendSysMessage(out.str());
}

uint32 Pct(uint32 value, uint32 max) { return max ? value * 100 / max : 100; }

// WLO3: the bot's place and its groups: `map=<arena|bg|world> active=<n> wanted=<n> status=<prep|run|end|none>`
std::string ContextText(Player* bot)
{
    Battleground* const bg = bot->GetBattleground();
    Map* const map = bot->FindMap();
    bool const pvpMap = map && map->IsBattlegroundOrArena();
    std::string const kind = !pvpMap ? "world" : (bg && bg->isArena() ? "arena" : "bg");
    std::string status = "none";
    if (bg && pvpMap)
    {
        if (bg->GetStatus() == STATUS_WAIT_JOIN)
            status = "prep";
        else if (bg->GetStatus() == STATUS_IN_PROGRESS)
            status = "run";
        else if (bg->GetStatus() == STATUS_WAIT_LEAVE)
            status = "end";
    }
    std::ostringstream out;
    out << "map=" << kind << " active=" << uint32(bot->GetActiveSpec()) << " wanted=" << uint32(WantedGroup(bot))
        << " status=" << status;
    return out.str();
}

// swap <bot> pvp|pve: the swap's body now, with the context forced (rows id 1): ok when that group is active after it
// and health and mana kept their share, wait when it deferred or waits, else error
void Swap(ChatHandler* handler, Player* bot, std::vector<std::string> const& rest)
{
    if (rest.empty() || (rest[0] != "pvp" && rest[0] != "pve"))
    {
        handler->SendErrorMessage("LOADOUT check {}: error, swap needs pvp or pve", bot->GetName());
        return;
    }
    uint8 const want = rest[0] == "pvp" ? 1 : 0;
    uint32 const healthBefore = Pct(bot->GetHealth(), bot->GetMaxHealth());
    uint32 const manaBefore = Pct(bot->GetPower(POWER_MANA), bot->GetMaxPower(POWER_MANA));
    LoadoutRules::SwapStep const step = Converge(bot, int8(want), 1, true);
    uint32 const health = Pct(bot->GetHealth(), bot->GetMaxHealth());
    uint32 const mana = Pct(bot->GetPower(POWER_MANA), bot->GetMaxPower(POWER_MANA));
    std::vector<std::string> faults;
    if (step == LoadoutRules::SwapStep::Swap && health + 1 < healthBefore)
        faults.push_back("health " + std::to_string(healthBefore) + "% -> " + std::to_string(health) + "%");
    if (step == LoadoutRules::SwapStep::Swap && mana + 1 < manaBefore)
        faults.push_back("mana " + std::to_string(manaBefore) + "% -> " + std::to_string(mana) + "%");
    bool const waits = step == LoadoutRules::SwapStep::Defer || step == LoadoutRules::SwapStep::Wait;
    std::string const verdict =
        !faults.empty() ? "error" : (bot->GetActiveSpec() == want ? "ok" : (waits ? "wait" : "error"));
    std::ostringstream out;
    out << "LOADOUT check " << bot->GetName() << ": " << verdict << ", swap " << rest[0] << " "
        << LoadoutRules::SwapStepName(step) << " active=" << uint32(bot->GetActiveSpec()) << " health=" << health
        << " mana=" << mana;
    for (std::string const& fault : faults)
        out << "; " << fault;
    handler->SendSysMessage(out.str());
}

// context <bot> [prep]: ok when the active group is the one the bot's place wants (with prep: and the bot's
// battleground or arena still in its preparation, the gates closed)
void Context(ChatHandler* handler, Player* bot, std::vector<std::string> const& rest)
{
    std::string const text = ContextText(bot);
    bool const wantPrep = !rest.empty() && rest[0] == "prep";
    bool const ok =
        bot->GetActiveSpec() == WantedGroup(bot) && (!wantPrep || text.find("status=prep") != std::string::npos);
    handler->PSendSysMessage("LOADOUT check {}: {}, context {}", bot->GetName(), ok ? "ok" : "error", text);
}

// login <bot>: the login's block (the swap, then WLO2's reset check; rows id 1): ok when the place's group is active
// after it and no group was reset, wait when the swap deferred
void Login(ChatHandler* handler, Player* bot)
{
    LoadoutRules::SwapStep const step = Converge(bot, -1, 1, false);
    PlayerbotFactory factory(bot, bot->GetLevel());
    std::array<LoadoutRules::GroupReset, 2> const steps = factory.CheckTalentGroups();
    bool const reset =
        steps[0].step == LoadoutRules::GroupStep::Reset || steps[1].step == LoadoutRules::GroupStep::Reset;
    bool const waits = step == LoadoutRules::SwapStep::Defer || step == LoadoutRules::SwapStep::Wait;
    std::string const verdict =
        reset ? "error" : (bot->GetActiveSpec() == WantedGroup(bot) ? "ok" : (waits ? "wait" : "error"));
    handler->PSendSysMessage("LOADOUT check {}: {}, login {} {} reset g1={} g2={}", bot->GetName(), verdict,
                             LoadoutRules::SwapStepName(step), ContextText(bot), StepName(steps[0]),
                             StepName(steps[1]));
}

// The slots a store or restore verb names: <slot> or all (the given list)
bool SlotsOf(std::vector<std::string> const& rest, std::vector<uint8> const& all, std::vector<uint8>& slots)
{
    if (rest.empty())
        return false;

    if (rest[0] == "all")
    {
        slots = all;
        return true;
    }

    int const slot = std::atoi(rest[0].c_str());
    if (slot < 0 || slot >= LoadoutStoreRules::SLOTS || std::to_string(slot) != rest[0])
        return false;

    slots.push_back(uint8(slot));
    return true;
}

std::string SlotList(std::vector<uint8> const& slots)
{
    std::string text;
    for (uint8 const slot : slots)
        text += (text.empty() ? "" : ",") + std::to_string(slot);

    return text.empty() ? "none" : text;
}

// store|restore <bot> <slot>|all (WLO4, test-only): `LOADOUT check <bot>: ok|error, <verb> done=<n> slots=<list>
// refused=<slot>:<reason>,..`; error when a slot was refused or none was named
void StoreOrRestore(ChatHandler* handler, Player* bot, std::string const& verb, std::vector<std::string> const& rest)
{
    bool const store = verb == "store";
    std::vector<uint8> worn;
    for (uint8 slot = 0; slot < LoadoutStoreRules::SLOTS; ++slot)
        if (bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            worn.push_back(slot);

    std::vector<uint8> slots;
    if (!SlotsOf(rest, store ? worn : LoadoutStore::StoredSlots(bot, 0), slots))
    {
        handler->PSendSysMessage("LOADOUT check {}: error, {} needs <slot 0-18>|all", bot->GetName(), verb);
        return;
    }

    std::vector<uint8> done;
    std::string refused;
    for (uint8 const slot : slots)
    {
        std::string const refusal = store ? LoadoutStore::Store(bot, slot) : LoadoutStore::Restore(bot, 0, slot);
        if (refusal.empty())
            done.push_back(slot);
        else
            refused += (refused.empty() ? "" : ",") + std::to_string(slot) + ":" + refusal;
    }

    bool const ok = !done.empty() && refused.empty();
    handler->PSendSysMessage("LOADOUT check {}: {}, {} done={} slots={} refused={}", bot->GetName(),
                             ok ? "ok" : "error", verb, done.size(), SlotList(done),
                             refused.empty() ? "none" : refused);
}

// items <bot> [<slot>] (WLO4): a count line, then one line per worn or stored item
void Items(ChatHandler* handler, Player* bot, std::vector<std::string> const& rest)
{
    int32 const slot = rest.empty() ? -1 : std::atoi(rest[0].c_str());
    std::vector<std::string> const lines = LoadoutStore::ItemLines(bot, slot);
    uint32 const stored = uint32(LoadoutStore::StoredSlots(bot, 0).size());
    handler->PSendSysMessage("LOADOUT items {}: count={} stored={}", bot->GetName(), lines.size(), stored);
    for (std::string const& line : lines)
        handler->PSendSysMessage("LOADOUT items {}: {}", bot->GetName(), line);
}

// delete <bot> (WLO4, test-only): an offline random bot's complete delete (BotStores::Delete, as a retire): `LOADOUT
// check <bot>: ok|error, delete guid=<n> stored=<rows>`
bool DeleteOffline(ChatHandler* handler, std::string const& name)
{
    ObjectGuid const guid = sCharacterCache->GetCharacterGuidByName(name);
    if (guid.IsEmpty())
    {
        handler->SendErrorMessage("LOADOUT check {}: error, delete: no such character", name);
        return false;
    }

    if (ObjectAccessor::FindConnectedPlayer(guid))
    {
        handler->SendErrorMessage("LOADOUT check {}: error, delete: online", name);
        return false;
    }

    uint32 const account = sCharacterCache->GetCharacterAccountIdByGuid(guid);
    if (!sPlayerbotAIConfig.IsInRandomAccountList(account))
    {
        handler->SendErrorMessage("LOADOUT check {}: error, delete: not a random bot's character", name);
        return false;
    }

    uint32 const stored = LoadoutStore::StoredCount(guid.GetCounter());
    BotStores::Delete(guid.GetCounter(), account);
    handler->PSendSysMessage("LOADOUT check {}: ok, delete guid={} stored={}", name, guid.GetCounter(), stored);
    return true;
}

void Usage(ChatHandler* handler)
{
    handler->SendErrorMessage(
        "Usage: playerbots loadout show <bot> | check <bot> [<level>] | rank <bot> | reset <bot> [<g1> <g2>] | stamp "
        "<bot> <1|2> cap <n> | pvpspec <bot> <n>|other | swap <bot> pvp|pve | context <bot> [prep] | login <bot> | "
        "items <bot> [<slot>] | store <bot> <slot>|all | restore <bot> <slot>|all | delete <bot>");
}
}  // namespace

bool HandleCommand(ChatHandler* handler, char const* args)
{
    std::istringstream in(args ? args : "");
    std::string verb;
    std::string botName;
    in >> verb >> botName;
    std::vector<std::string> rest;
    for (std::string word; in >> word;)
        rest.push_back(word);
    uint32 const wantLevel = verb == "check" && !rest.empty() ? uint32(std::atoi(rest[0].c_str())) : 0;
    if (verb.empty() || botName.empty())
    {
        Usage(handler);
        return false;
    }
    // WLO4's test verbs move or delete a bot's items: only on a lab (the gate of lab copies)
    if ((verb == "store" || verb == "restore" || verb == "delete") && !LabCopyMgr::IsLabServer())
    {
        handler->SendErrorMessage("LOADOUT check {}: error, {} is test-only: only on a lab server", botName, verb);
        return false;
    }
    if (verb == "delete")
        return DeleteOffline(handler, botName);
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
    else if (verb == "rank")
        Rank(handler, bot);
    else if (verb == "reset")
        Reset(handler, bot, rest);
    else if (verb == "stamp")
        PlantStamp(handler, bot, rest);
    else if (verb == "pvpspec")
        SetPvpSpec(handler, bot, rest);
    else if (verb == "swap")
        Swap(handler, bot, rest);
    else if (verb == "context")
        Context(handler, bot, rest);
    else if (verb == "login")
        Login(handler, bot);
    else if (verb == "items")
        Items(handler, bot, rest);
    else if (verb == "store" || verb == "restore")
        StoreOrRestore(handler, bot, verb, rest);
    else
    {
        Usage(handler);
        return false;
    }
    return true;
}
}  // namespace Loadout
