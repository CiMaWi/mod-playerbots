/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Loadout.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "Bag.h"
#include "Battleground.h"
#include "BotStores.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "GlyphReader.h"
#include "LabCopies.h"
#include "LoadoutRules.h"
#include "LoadoutStore.h"
#include "LoadoutStoreRules.h"
#include "LoadoutSwap.h"
#include "LoadoutSwapPlan.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotFactory.h"
#include "Playerbots.h"
#include "RandomPlayerbotMgr.h"
#include "Upkeep.h"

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
    std::vector<GlyphRules::Slots> const glyphs = GlyphReader::SlotsOf(bot);
    for (size_t g = 0; g < GROUPS && g < glyphs.size(); ++g)
        groups.group[g].glyphs = uint32(
            std::count_if(glyphs[g].begin(), glyphs[g].end(), [](GlyphRules::Slot const& slot) { return slot.glyph; }));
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

// glyphs <bot>: what the groups lack is worked out now (GlyphReader::Refresh), then each group's slots and the places
void Glyphs(ChatHandler* handler, Player* bot)
{
    GlyphReader::Refresh(bot);
    std::vector<GlyphRules::Slots> const slots = GlyphReader::SlotsOf(bot);
    std::shared_ptr<GlyphReader::Missing const> const missing = GlyphReader::MissingOf(bot->GetGUID().GetCounter());
    std::ostringstream out;
    out << "LOADOUT glyphs " << bot->GetName() << ": level=" << uint32(bot->GetLevel())
        << " active=" << uint32(bot->GetActiveSpec());
    for (size_t g = 0; g < GROUPS && g < slots.size(); ++g)
    {
        out << " g" << g + 1 << "=";
        for (size_t slot = 0; slot < slots[g].size(); ++slot)
            out << (slot ? "," : "") << slots[g][slot].glyph;
        out << " lacks=";
        bool any = false;
        if (missing)
            for (GlyphRules::Place const& place : (*missing)[g])
            {
                out << (any ? "," : "") << uint32(place.slot) << ":" << place.glyph.item;
                any = true;
            }
        out << (any ? "" : "none");
    }
    handler->SendSysMessage(out.str());
}

// check <bot> [<level>] [noglyphs]: noglyphs: no group holds a glyph (a bot that keeps its possessions and has bought
// none, after its setup or a swap)
void Check(ChatHandler* handler, Player* bot, uint32 wantLevel, bool noGlyphs)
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
    if (noGlyphs)
    {
        for (uint8 g = 0; g < GROUPS; ++g)
            if (groups.group[g].glyphs)
                faults.push_back("group " + std::to_string(g + 1) + " has " + std::to_string(groups.group[g].glyphs) +
                                 " glyphs");
    }
    // WLO3: a bot that is granted glyphs has them in both groups; none in either at the level is the glyph pick's gap
    // (no glyph of the class and spec at it). A bot that keeps its possessions has the ones it bought
    else if (level >= GLYPH_LEVEL && groups.count == GROUPS && !groups.group[1].glyphs &&
             Upkeep::Granted(bot, UpkeepKind::Glyph))
    {
        if (groups.group[0].glyphs)
            faults.push_back("group 2 has no glyphs");
        else
            gaps.push_back("no group has glyphs");
    }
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

// display <bot> on|off (WLO9): the display interface's body now, rows id 1: ok when it showed (on) or the show ended
// (off), none with the reason word when it did not show or its end was deferred (dead, combat, busy)
void Display(ChatHandler* handler, Player* bot, std::vector<std::string> const& rest)
{
    if (rest.empty() || (rest[0] != "on" && rest[0] != "off"))
    {
        handler->SendErrorMessage("LOADOUT check {}: error, display needs on or off", bot->GetName());
        return;
    }
    bool const on = rest[0] == "on";
    std::string const why = DisplayNow(bot, on, 1);
    // the word `refused` stays out of the reply: the scenario runner reads it in a stimulus's answer as a refusal of
    // the command itself; "none" is the verdict of a show that did not start (the reason follows as `why`)
    handler->PSendSysMessage("LOADOUT check {}: {}, display {} wears={} active={} why={}", bot->GetName(),
                             why.empty() ? "ok" : "none", rest[0], WearsPvpSet(bot) ? 1 : 0,
                             uint32(bot->GetActiveSpec()), why.empty() ? "-" : why);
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

// A set or key word of a store verb: 0 <= n < limit, else -1
int SmallNumber(std::vector<std::string> const& rest, size_t index, int fallback, int limit)
{
    if (rest.size() <= index)
        return fallback;

    int const n = std::atoi(rest[index].c_str());
    return n >= 0 && n < limit && std::to_string(n) == rest[index] ? n : -1;
}

// store|restore|mark|unmark <bot> <slot>|all [<set> [<key>]] (WLO4, WLO5b; test-only): `LOADOUT check <bot>:
// ok|error, <verb> done=<n> slots=<list> refused=<slot>:<reason>,..`; error when a slot was refused or none was named.
// store: the worn item of the slot into the set (default 0) under key (default the slot); restore: the item of the
// set's key (default the slot) onto the slot; mark|unmark: a set-3 row of the worn item. "all" moves every worn slot
// (store, mark) or every key of the set (restore, unmark) in one batch, key = slot
void StoreOrRestore(ChatHandler* handler, Player* bot, std::string const& verb, std::vector<std::string> const& rest)
{
    bool const marks = verb == "mark" || verb == "unmark";
    bool const takes = verb == "store" || verb == "mark";
    int const set = marks ? LoadoutStoreRules::PVP_WORN_SET
                          : SmallNumber(rest, 1, LoadoutStoreRules::TEST_SET, LoadoutStoreRules::SETS);
    int const key = marks ? -2 : SmallNumber(rest, 2, -2, LoadoutStoreRules::SLOTS);  // -2: the slot
    std::vector<uint8> worn;
    for (uint8 slot = 0; slot < LoadoutStoreRules::SLOTS; ++slot)
        if (bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            worn.push_back(slot);

    std::vector<uint8> slots;
    if (set < 0 || key == -1 || !SlotsOf(rest, takes ? worn : LoadoutStore::StoredSlots(bot, uint8(set)), slots))
    {
        handler->PSendSysMessage("LOADOUT check {}: error, {} needs <slot 0-18>|all [<set 0-3> [<key 0-18>]]",
                                 bot->GetName(), verb);
        return;
    }

    bool const all = rest[0] == "all";
    LoadoutStore::Batch batch(bot);
    std::vector<uint8> done;
    std::string refused;
    for (uint8 const slot : slots)
    {
        uint8 const k = key < 0 || all ? slot : uint8(key);
        LoadoutStore::Batch* const b = all ? &batch : nullptr;
        std::string refusal;
        if (verb == "store")
            refusal = LoadoutStore::Store(bot, slot, uint8(set), k, b);
        else if (verb == "restore")
            refusal = LoadoutStore::Restore(bot, uint8(set), k, slot, b);
        else if (verb == "mark")
            refusal = LoadoutStore::Mark(bot, slot, b);
        else
            refusal = LoadoutStore::Unmark(bot, slot, b);
        if (refusal.empty())
            done.push_back(slot);
        else
            refused += (refused.empty() ? "" : ",") + std::to_string(slot) + ":" + refusal;
    }
    batch.Commit();

    bool const ok = !done.empty() && refused.empty();
    handler->PSendSysMessage("LOADOUT check {}: {}, {} done={} slots={} refused={}", bot->GetName(),
                             ok ? "ok" : "error", verb, done.size(), SlotList(done),
                             refused.empty() ? "none" : refused);
}

// empty <bot> (test-only): every item stored in the PvP set destroyed, so a case stores its own pieces into a bare set
// (`store` refuses a key that holds one): `LOADOUT check <bot>: ok|error, empty done=<n> slots=<list>
// refused=<slot>:<reason>,..`; ok when the set held none, error while the bot wears its PvP set
void EmptyPvpSet(ChatHandler* handler, Player* bot)
{
    uint8 const set = LoadoutStoreRules::PVP_SET;
    std::vector<uint8> done;
    std::string refused;
    if (LoadoutStore::WearsPvpSet(bot->GetGUID().GetCounter()))
        refused = "all:the PvP set is worn";
    else
    {
        LoadoutStore::Batch batch(bot);
        for (uint8 const key : LoadoutStore::StoredSlots(bot, set))
        {
            std::string const refusal = LoadoutStore::Discard(bot, set, key, &batch);
            if (refusal.empty())
                done.push_back(key);
            else
                refused += (refused.empty() ? "" : ",") + std::to_string(key) + ":" + refusal;
        }
        batch.Commit();
    }

    handler->PSendSysMessage("LOADOUT check {}: {}, empty done={} slots={} refused={}", bot->GetName(),
                             refused.empty() ? "ok" : "error", done.size(), SlotList(done),
                             refused.empty() ? "none" : refused);
}

// take <bot> <item guid> [<set> [<key>]] | bag <bot> <key> [<set>] (WLO6b, test-only): `LOADOUT check <bot>: ok|error,
// take|bag item=<guid> entry=<n> set=<n> key=<n>[ refused=<reason>]`. take: the bag item into the set (0 or 1,
// default 1) under key (default the first slot it goes on), a take into set 1 writes the Loadout row pvp stored id 1;
// bag: the item of the set's key (set default 1) into the bags
void BagMove(ChatHandler* handler, Player* bot, std::string const& verb, std::vector<std::string> const& rest)
{
    bool const take = verb == "take";
    int const set = SmallNumber(rest, 1, LoadoutStoreRules::PVP_SET, LoadoutStoreRules::SETS);
    uint32 itemGuid = 0;
    uint32 entry = 0;
    int key = -1;
    if (take && !rest.empty())
    {
        itemGuid = uint32(std::strtoul(rest[0].c_str(), nullptr, 10));
        Item const* item = bot->GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(itemGuid));
        entry = item ? item->GetEntry() : 0;
        key = SmallNumber(rest, 2, -2, LoadoutStoreRules::SLOTS);
        if (key == -2)
            key = item ? int(bot->FindEquipSlot(item->GetTemplate(), NULL_SLOT, true)) : int(NULL_SLOT);
    }
    else if (!take && !rest.empty())
    {
        key = SmallNumber(rest, 0, -1, LoadoutStoreRules::SLOTS);
        if (key >= 0 && set >= 0)
        {
            itemGuid = LoadoutStore::RowItem(bot, uint8(set), uint8(key));
            Item const* item = LoadoutStore::StoredItem(bot, uint8(set), uint8(key));
            entry = item ? item->GetEntry() : 0;
        }
    }
    if (set < 0 || key < 0 || (take && !itemGuid))
    {
        handler->PSendSysMessage("LOADOUT check {}: error, {} needs {}", bot->GetName(), verb,
                                 take ? "<item guid> [<set 0-1> [<key 0-18>]]" : "<key 0-18> [<set 0-1>]");
        return;
    }

    std::string const refusal = take ? LoadoutStore::TakeFromBags(bot, itemGuid, uint8(set), uint8(key))
                                     : LoadoutStore::PutInBags(bot, uint8(set), uint8(key));
    if (refusal.empty() && take && set == LoadoutStoreRules::PVP_SET)
        LoadoutStore::NotePvpStored(bot, entry, LoadoutStore::PvpStoredBy::Fixture);
    handler->PSendSysMessage("LOADOUT check {}: {}, {} item={} entry={} set={} key={}{}", bot->GetName(),
                             refusal.empty() ? "ok" : "error", verb, itemGuid, entry, set, key,
                             refusal.empty() ? "" : " refused=" + refusal);
}

// The bot's items in the backpack and in its equipped bags (the bags themselves not counted)
uint32 BaggedCount(Player* bot)
{
    uint32 count = 0;
    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        if (bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            ++count;

    for (uint8 bag = INVENTORY_SLOT_BAG_START; bag < INVENTORY_SLOT_BAG_END; ++bag)
        if (Bag const* const container = bot->GetBagByPos(bag))
            for (uint32 slot = 0; slot < container->GetBagSize(); ++slot)
                if (container->GetItemByPos(uint8(slot)))
                    ++count;

    return count;
}

// items <bot> [<slot>] (WLO4, WLO5b): a count line, then one line per worn or stored item. The count line:
// `count=<lines> stored=<items the store holds> total=<worn + stored + bagged> bagged=<backpack and bag items>
// sets=<rows of set 0>,<1>,<2>,<3> wears=<0|1> held=<0|1>` (wears: Loadout::WearsPvpSet; held: the gear upkeep's gate)
void Items(ChatHandler* handler, Player* bot, std::vector<std::string> const& rest)
{
    int32 const slot = rest.empty() ? -1 : std::atoi(rest[0].c_str());
    std::vector<std::string> const lines = LoadoutStore::ItemLines(bot, slot);
    std::array<size_t, LoadoutStoreRules::SETS> sets{};
    for (uint8 set = 0; set < LoadoutStoreRules::SETS; ++set)
        sets[set] = LoadoutStore::StoredSlots(bot, set).size();

    uint32 const stored = uint32(sets[0] + sets[1] + sets[2]);
    uint32 worn = 0;
    for (uint8 s = 0; s < LoadoutStoreRules::SLOTS; ++s)
        if (bot->GetItemByPos(INVENTORY_SLOT_BAG_0, s))
            ++worn;

    uint32 const bagged = BaggedCount(bot);
    handler->PSendSysMessage(
        "LOADOUT items {}: count={} stored={} total={} bagged={} sets={},{},{},{} wears={} held={}", bot->GetName(),
        lines.size(), stored, worn + stored + bagged, bagged, sets[0], sets[1], sets[2], sets[3],
        WearsPvpSet(bot) ? 1 : 0, GearUpkeepHeld(bot) ? 1 : 0);
    for (std::string const& line : lines)
        handler->PSendSysMessage("LOADOUT items {}: {}", bot->GetName(), line);
}

// trip <bot> home [pve]|entered [some]|back|again|granted (WLO5b, test-only): the swap's round trip against a snapshot,
// a `LOADOUT check <bot>: ok|error, trip <phase> ..` row each. home: every worn slot's item line (guid, entry,
// enchantments, gems, suffix, durability) and the gear's guids (worn and stored in sets 0-2) kept; entered: the slots
// whose item changed are the executed plan's wear slots (with some: at least one), the store's set 2 holds the
// displaced items, the gear upkeep's gate (Loadout::GearUpkeepHeld) holds exactly while a row of set 2 or 3 exists, and
// the worn guids are kept as the PvP set's; back: every slot as at home, no row of set 2 or 3, the gate open; again:
// the worn guids equal the PvP set's of the first entry. Every phase after home: the gear's guids are home's (no item
// of the gear created, destroyed or moved into the bags; total and bagged are printed, the bot's own AI uses and gains
// consumables). WLO7: `home pve` keeps only the PvE side's guids (worn items without a set-3 marker, sets 0 and 2), for
// a bot whose PvP set the ladder's grant may replace during the trip; `granted` (the PvP set not worn) checks the
// grant's replace-by-slot against set 1 at home or the last `granted`: a key whose entry is unchanged keeps its guid, a
// changed or new key holds a new item, at least one key changed; it then takes set 1 and the gear as the new snapshot
struct TripSnap
{
    std::array<std::string, LoadoutStoreRules::SLOTS> lines;
    std::array<uint32, LoadoutStoreRules::SLOTS> pvp{};
    std::set<uint32> gear;
    std::map<uint8, std::pair<uint32, uint32>> set1;  // key -> item guid, entry
    bool entered = false;
    bool pve = false;
};

// The guids of the bot's gear: worn and stored in sets 0-2; pve: worn without a set-3 marker, sets 0 and 2
std::set<uint32> GearGuids(Player* bot, bool pve = false)
{
    std::set<uint32> gear;
    std::vector<uint8> const marked =
        pve ? LoadoutStore::StoredSlots(bot, LoadoutStoreRules::PVP_WORN_SET) : std::vector<uint8>{};
    for (uint8 s = 0; s < LoadoutStoreRules::SLOTS; ++s)
        if (Item const* const item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, s))
            if (std::find(marked.begin(), marked.end(), s) == marked.end())
                gear.insert(item->GetGUID().GetCounter());
    for (uint8 set = 0; set < LoadoutStoreRules::PVP_WORN_SET; ++set)
        if (!pve || set != LoadoutStoreRules::PVP_SET)
            for (uint8 const key : LoadoutStore::StoredSlots(bot, set))
                gear.insert(LoadoutStore::RowItem(bot, set, key));
    return gear;
}

// Set 1 by key: the stored item's guid and entry
std::map<uint8, std::pair<uint32, uint32>> PvpSetOf(Player* bot)
{
    std::map<uint8, std::pair<uint32, uint32>> set1;
    for (uint8 const key : LoadoutStore::StoredSlots(bot, LoadoutStoreRules::PVP_SET))
        if (Item const* const item = LoadoutStore::StoredItem(bot, LoadoutStoreRules::PVP_SET, key))
            set1[key] = {item->GetGUID().GetCounter(), item->GetEntry()};
    return set1;
}

std::unordered_map<uint32, TripSnap>& Trips()
{
    static std::unordered_map<uint32, TripSnap> trips;
    return trips;
}

uint32 WornGuid(Player* bot, uint8 slot)
{
    Item const* const item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
    return item ? item->GetGUID().GetCounter() : 0;
}

std::string WornLine(Player* bot, uint8 slot)
{
    for (std::string const& line : LoadoutStore::ItemLines(bot, slot))
        if (line.find(" where=worn") != std::string::npos)
            return line;
    return "empty";
}

void Trip(ChatHandler* handler, Player* bot, std::vector<std::string> const& rest)
{
    std::string const phase = rest.empty() ? "" : rest[0];
    uint32 const guid = bot->GetGUID().GetCounter();
    uint32 worn = 0;
    for (uint8 s = 0; s < LoadoutStoreRules::SLOTS; ++s)
        worn += WornGuid(bot, s) ? 1 : 0;
    uint32 stored = 0;
    for (uint8 set = 0; set < LoadoutStoreRules::PVP_WORN_SET; ++set)
        stored += uint32(LoadoutStore::StoredSlots(bot, set).size());
    uint32 const bagged = BaggedCount(bot);
    uint32 const total = worn + stored + bagged;
    size_t const pveRows = LoadoutStore::StoredSlots(bot, LoadoutStoreRules::PVE_SET).size();
    size_t const marks = LoadoutStore::StoredSlots(bot, LoadoutStoreRules::PVP_WORN_SET).size();
    std::vector<std::string> faults;
    std::ostringstream detail;
    auto const it = Trips().find(guid);
    if (phase == "home")
    {
        TripSnap snap;
        for (uint8 s = 0; s < LoadoutStoreRules::SLOTS; ++s)
            snap.lines[s] = WornLine(bot, s);
        snap.pve = rest.size() > 1 && rest[1] == "pve";
        snap.gear = GearGuids(bot, snap.pve);
        snap.set1 = PvpSetOf(bot);
        Trips()[guid] = snap;
        size_t const pvp = LoadoutStore::StoredSlots(bot, LoadoutStoreRules::PVP_SET).size();
        if (!pvp)
            faults.push_back("no PvP item in set 1");
        if (pveRows || marks)
            faults.push_back("the PvP set is worn already");
        detail << " worn=" << worn << " pvp=" << pvp;
    }
    else if (it == Trips().end() || (phase != "entered" && phase != "back" && phase != "again" && phase != "granted"))
        faults.push_back(it == Trips().end() ? "no home snapshot" : "phase must be home|entered|back|again|granted");
    else if (phase == "granted")
    {
        TripSnap& snap = it->second;
        std::map<uint8, std::pair<uint32, uint32>> const now = PvpSetOf(bot);
        std::set<uint32> before;
        for (auto const& [key, item] : snap.set1)
            before.insert(item.first);
        uint32 kept = 0;
        std::string list;
        for (auto const& [key, item] : now)
        {
            auto const was = snap.set1.find(key);
            if (was != snap.set1.end() && was->second.second == item.second)
            {
                if (was->second.first != item.first)
                    faults.push_back("key " + std::to_string(key) + " entry " + std::to_string(item.second) +
                                     " unchanged but guid " + std::to_string(item.first) + " was " +
                                     std::to_string(was->second.first));
                else
                    ++kept;
                continue;
            }
            list += (list.empty() ? "" : ",") + std::to_string(key);
            if (before.contains(item.first))
                faults.push_back("key " + std::to_string(key) + " changed but keeps guid " +
                                 std::to_string(item.first));
        }
        if (list.empty())
            faults.push_back("the grant changed no key");
        if (pveRows || marks)
            faults.push_back("the PvP set is worn");
        snap.set1 = now;
        snap.gear = GearGuids(bot, snap.pve);
        detail << " kept=" << kept << " changed=" << (list.empty() ? "none" : list);
    }
    else if (phase == "back")
    {
        TripSnap const& snap = it->second;
        for (uint8 s = 0; s < LoadoutStoreRules::SLOTS; ++s)
        {
            std::string const line = WornLine(bot, s);
            if (line != snap.lines[s])
                faults.push_back("slot " + std::to_string(s) + " " + line + " was " + snap.lines[s]);
        }
        if (pveRows || marks)
            faults.push_back("rows of set 2/3 left: " + std::to_string(pveRows) + "/" + std::to_string(marks));
        if (GearUpkeepHeld(bot))
            faults.push_back("the gear upkeep is still held");
    }
    else
    {
        TripSnap& snap = it->second;
        LoadoutRules::SwapPlan const* const plan = ExecutedPlan(bot);
        std::set<uint8> wears;
        size_t displaced = 0;
        if (plan)
            for (LoadoutRules::SwapMove const& move : plan->moves)
            {
                wears.insert(move.wear);
                displaced += move.pveGuid ? 1 : 0;
            }
        std::set<uint8> changed;
        std::string list;
        for (uint8 s = 0; s < LoadoutStoreRules::SLOTS; ++s)
        {
            uint32 const now = WornGuid(bot, s);
            std::string const& line = snap.lines[s];
            bool const differs =
                line == "empty" ? now != 0 : line.find(" guid=" + std::to_string(now) + " ") == std::string::npos;
            if (differs)
            {
                changed.insert(s);
                list += (list.empty() ? "" : ",") + std::to_string(s);
            }
        }
        if (phase == "entered")
        {
            if (wears.empty() && rest.size() > 1 && rest[1] == "some")
                faults.push_back("the plan moved nothing");
            if (changed != wears)
                faults.push_back("changed slots differ from the plan's");
            if (pveRows != displaced)
                faults.push_back("set 2 holds " + std::to_string(pveRows) + ", the plan displaced " +
                                 std::to_string(displaced));
            if (GearUpkeepHeld(bot) != (pveRows || marks))
                faults.push_back(std::string("the gear upkeep is ") + (pveRows || marks ? "not held" : "held") +
                                 " while the PvP set is " + (pveRows || marks ? "worn" : "not worn"));
            for (uint8 s = 0; s < LoadoutStoreRules::SLOTS; ++s)
                snap.pvp[s] = WornGuid(bot, s);
            snap.entered = true;
        }
        else
        {
            if (!snap.entered)
                faults.push_back("no first entry");
            for (uint8 s = 0; s < LoadoutStoreRules::SLOTS; ++s)
                if (snap.entered && WornGuid(bot, s) != snap.pvp[s])
                    faults.push_back("slot " + std::to_string(s) + " guid " + std::to_string(WornGuid(bot, s)) +
                                     " first entry " + std::to_string(snap.pvp[s]));
        }
        detail << " moves=" << (plan ? plan->moves.size() : 0) << " changed=" << (list.empty() ? "none" : list);
    }
    if (phase != "home" && phase != "granted" && it != Trips().end())
    {
        std::set<uint32> const gear = GearGuids(bot, it->second.pve);
        for (uint32 const item : it->second.gear)
            if (!gear.contains(item))
                faults.push_back("gear item " + std::to_string(item) + " missing");
        for (uint32 const item : gear)
            if (!it->second.gear.contains(item))
                faults.push_back("gear item " + std::to_string(item) + " new");
    }
    std::ostringstream out;
    out << "LOADOUT check " << bot->GetName() << ": " << (faults.empty() ? "ok" : "error") << ", trip " << phase
        << " total=" << total << " bagged=" << bagged << " sets2/3=" << pveRows << "/" << marks << detail.str();
    for (std::string const& fault : faults)
        out << "; " << fault;
    handler->SendSysMessage(out.str());
}

// plan <bot> (WLO5b): the PvP plan the bot's last swap executed: `LOADOUT plan <bot>: moves=<n>
// <wear>:<from>:<pvpGuid>:<pveGuid>,..`
void Plan(ChatHandler* handler, Player* bot)
{
    handler->PSendSysMessage("LOADOUT plan {}: {}", bot->GetName(), PlanText(bot));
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
        "Usage: playerbots loadout show <bot> | check <bot> [<level>] [noglyphs] | glyphs <bot> | rank <bot> | "
        "reset <bot> [<g1> <g2>] | stamp "
        "<bot> <1|2> cap <n> | pvpspec <bot> <n>|other | swap <bot> pvp|pve | display <bot> on|off | context <bot> "
        "[prep] | login <bot> | "
        "items <bot> [<slot>] | plan <bot> | trip <bot> home [pve]|entered [some]|back|again|granted | store|restore "
        "<bot> "
        "<slot>|all "
        "[<set> [<key>]] | mark|unmark <bot> "
        "<slot>|all | empty <bot> | take <bot> <item guid> [<set> [<key>]] | bag <bot> <key> [<set>] | delete <bot>");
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
    // WLO4's test verbs move or delete a bot's items, WLO5b's trip keeps test snapshots and the forced swap moves its
    // gear (WLO8): only on a lab (the gate of lab copies)
    bool const moves = verb == "store" || verb == "restore" || verb == "mark" || verb == "unmark" || verb == "swap";
    bool const bagMoves = verb == "take" || verb == "bag";
    if ((moves || bagMoves || verb == "empty" || verb == "delete" || verb == "trip" || verb == "display") &&
        !LabCopyMgr::IsLabServer())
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
        Check(handler, bot, wantLevel, std::find(rest.begin(), rest.end(), "noglyphs") != rest.end());
    else if (verb == "glyphs")
        Glyphs(handler, bot);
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
    else if (verb == "display")
        Display(handler, bot, rest);
    else if (verb == "context")
        Context(handler, bot, rest);
    else if (verb == "login")
        Login(handler, bot);
    else if (verb == "items")
        Items(handler, bot, rest);
    else if (verb == "plan")
        Plan(handler, bot);
    else if (verb == "trip")
        Trip(handler, bot, rest);
    else if (moves)
        StoreOrRestore(handler, bot, verb, rest);
    else if (verb == "empty")
        EmptyPvpSet(handler, bot);
    else if (bagMoves)
        BagMove(handler, bot, verb, rest);
    else
    {
        Usage(handler);
        return false;
    }
    return true;
}
}  // namespace Loadout
