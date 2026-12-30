/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Fixture.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "AiFactory.h"
#include "ArenaTeam.h"
#include "ArenaTeamMgr.h"
#include "Chat.h"
#include "ClassQuestCompletion.h"
#include "DBCStores.h"
#include "Item.h"
#include "LabCopies.h"
#include "LoadoutBuy.h"
#include "LoadoutGrantRules.h"
#include "LoadoutRules.h"
#include "LoadoutStore.h"
#include "LoadoutStoreRules.h"
#include "LoadoutSwap.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotFactory.h"
#include "Playerbots.h"
#include "PvpTestShop.h"
#include "SpellMgr.h"
#include "StringFormat.h"

namespace Fixture
{
namespace
{
// A premade spec's talents as the factory's template walks them: its points per tab over every level's link, and each
// talent as one key (tab page, row, column)
struct SpecShape
{
    uint32 points[3] = {0, 0, 0};
    std::set<uint32> keys;
    uint32 tab = 0;
    // the deepest talent (highest row) the template takes in its own tab: the talent that defines the spec
    uint32 definingKey = 0;
    bool hasDefining = false;
};

uint32 KeyOf(uint32 tab, uint32 row, uint32 col) { return (tab << 16) | (row << 8) | col; }

// The one link a bot of the level learns under the server's cap (PlayerbotFactory::CapLink, GP45)
SpecShape ShapeOf(uint32 cls, uint32 specNo, uint32 level)
{
    SpecShape shape;
    std::vector<std::vector<uint32>> const link =
        LoadoutRules::LinkBuild(PlayerbotFactory::CapLink(cls, specNo, level));
    for (std::vector<uint32> const& p : link)
        if (p.size() >= 4 && p[0] < 3)
        {
            shape.points[p[0]] += p[3];
            shape.keys.insert(KeyOf(p[0], p[1], p[2]));
        }
    for (uint32 i = 1; i < 3; ++i)
        if (shape.points[i] > shape.points[shape.tab])
            shape.tab = i;
    uint32 deepest = 0;
    for (std::vector<uint32> const& p : link)
        if (p.size() >= 4 && p[0] == shape.tab && (!shape.hasDefining || p[1] > deepest))
        {
            deepest = p[1];
            shape.definingKey = KeyOf(p[0], p[1], p[2]);
            shape.hasDefining = true;
        }
    return shape;
}

// every talent the bot owns in its active spec, as keys, and the ranks per tab (what AiFactory sums)
std::set<uint32> OwnedKeys(Player* bot)
{
    std::set<uint32> owned;
    for (auto const& [spellId, talent] : bot->GetTalentMap())
    {
        if ((bot->GetActiveSpecMask() & talent->specMask) == 0)
            continue;
        TalentSpellPos const* pos = GetTalentSpellPos(spellId);
        TalentEntry const* info = pos ? sTalentStore.LookupEntry(pos->talent_id) : nullptr;
        TalentTabEntry const* tab = info ? sTalentTabStore.LookupEntry(info->TalentTab) : nullptr;
        if (tab)
            owned.insert(KeyOf(tab->tabpage, info->Row, info->Col));
    }
    return owned;
}

std::string SlotList(std::vector<uint32> const& slots)
{
    if (slots.empty())
        return "-";
    std::ostringstream out;
    for (size_t i = 0; i < slots.size(); ++i)
        out << (i ? "," : "") << slots[i];
    return out.str();
}

struct Slots
{
    std::vector<uint32> filled;
    std::vector<uint32> empty;
    // empty slots a bot of this level can fill: the factory leaves a slot empty below its LoadoutRules::FilledFromLevel
    // (neck and head 30, rings and shoulders 20, trinkets 50), and the off hand and the ranged slot depend on the
    // weapon and the class
    std::vector<uint32> emptyHard;
};

Slots SlotsOf(Player* bot)
{
    Slots slots;
    uint32 const level = bot->GetLevel();
    for (uint32 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
    {
        if (slot == EQUIPMENT_SLOT_BODY || slot == EQUIPMENT_SLOT_TABARD)
            continue;
        if (bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
        {
            slots.filled.push_back(slot);
            continue;
        }
        slots.empty.push_back(slot);
        bool const soft = slot == EQUIPMENT_SLOT_OFFHAND || slot == EQUIPMENT_SLOT_RANGED ||
                          level < LoadoutRules::FilledFromLevel(slot);
        if (!soft)
            slots.emptyHard.push_back(slot);
    }
    return slots;
}

uint32 SpecCount(uint32 cls)
{
    uint32 count = 0;
    while (count < MAX_SPECNO && !sPlayerbotAIConfig.PremadeSpecName[cls][count].empty())
        ++count;
    return count;
}

bool EndsWith(std::string const& text, std::string const& tail)
{
    return text.size() >= tail.size() && text.compare(text.size() - tail.size(), tail.size(), tail) == 0;
}

// the full name, else `<name> pve`, else the first pve row that starts with the name; -1 when none
int SpecNoOf(uint32 cls, std::string const& name)
{
    uint32 const count = SpecCount(cls);
    for (uint32 i = 0; i < count; ++i)
        if (sPlayerbotAIConfig.PremadeSpecName[cls][i] == name)
            return int(i);
    for (uint32 i = 0; i < count; ++i)
        if (sPlayerbotAIConfig.PremadeSpecName[cls][i] == name + " pve")
            return int(i);
    for (uint32 i = 0; i < count; ++i)
    {
        std::string const& row = sPlayerbotAIConfig.PremadeSpecName[cls][i];
        if (row.compare(0, name.size(), name) == 0 && EndsWith(row, "pve"))
            return int(i);
    }
    return -1;
}

std::string NamesOf(uint32 cls)
{
    std::ostringstream out;
    for (uint32 i = 0; i < SpecCount(cls); ++i)
        out << (i ? ", " : "") << sPlayerbotAIConfig.PremadeSpecName[cls][i];
    return out.str();
}

uint32 SpentPoints(Player* bot)
{
    std::map<uint8, uint32> const tabs = AiFactory::GetPlayerSpecTabs(bot);
    uint32 spent = 0;
    for (auto const& [tab, ranks] : tabs)
        spent += ranks;
    return spent;
}

void Spec(ChatHandler* handler, Player* bot, std::string const& name)
{
    uint32 const cls = bot->getClass();
    if (name == "list")
    {
        for (uint32 i = 0; i < SpecCount(cls); ++i)
            handler->PSendSysMessage("FIXTURE spec {} list: {} {} tab={}", bot->GetName(), i,
                                     sPlayerbotAIConfig.PremadeSpecName[cls][i], ShapeOf(cls, i, bot->GetLevel()).tab);
        return;
    }
    int const specNo = SpecNoOf(cls, name);
    if (specNo < 0)
    {
        handler->SendErrorMessage("FIXTURE spec {}: error, no spec '{}' for class {}: {}", bot->GetName(), name, cls,
                                  NamesOf(cls));
        return;
    }
    PlayerbotFactory::InitTalentsBySpecNo(bot, specNo, true);
    PlayerbotFactory factory(bot, bot->GetLevel());
    factory.InitGlyphs(false, true);
    // Loadouts WLO1b: a random bot's second group follows, the PvP premade paired with the new spec
    factory.InitSecondTalentGroup(true, true);
    handler->PSendSysMessage("FIXTURE spec {}: ok, {} specno {} spent {} free {}", bot->GetName(),
                             sPlayerbotAIConfig.PremadeSpecName[cls][specNo], specNo, SpentPoints(bot),
                             bot->GetFreeTalentPoints());
}

void Spells(ChatHandler* handler, Player* bot)
{
    size_t const before = bot->GetSpellMap().size();
    PlayerbotFactory factory(bot, bot->GetLevel());
    factory.InitClassSpells();
    factory.InitAvailableSpells();
    // the class quests a character of this level did, as at its creation (upkeep WU40); queued until the quest index
    // is ready
    Planner::ClassQuestCompletion::Request(bot, Planner::ClassQuests::When::Creation);
    // Questing-3 QT35: the factory's strategies for the spec and the spells the bot now has, as at a login (AiFactory
    // reads both: a feral druid fights as a cat only with Cat Form), so the case's first fight is the spec's
    if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot))
        botAI->ResetStrategies();
    handler->PSendSysMessage("FIXTURE spells {}: ok, taught {} (spells {} -> {})", bot->GetName(),
                             bot->GetSpellMap().size() - before, before, bot->GetSpellMap().size());
}

void Gear(ChatHandler* handler, Player* bot)
{
    if (Loadout::GearUpkeepHeld(bot))
    {
        handler->PSendSysMessage("FIXTURE gear {}: ok, a PvP loadout is worn, left as it is", bot->GetName());
        return;
    }
    // quality 0: the factory takes Playerbots.RandomGearQualityLimit and RandomGearScoreLimit (the random bots'
    // limits, not the autogear command's)
    PlayerbotFactory factory(bot, bot->GetLevel());
    factory.InitEquipment(false);
    factory.InitAmmo();
    Slots const slots = SlotsOf(bot);
    handler->PSendSysMessage("FIXTURE gear {}: ok, filled {} empty {} (quality limit {})", bot->GetName(),
                             slots.filled.size(), SlotList(slots.empty), sPlayerbotAIConfig.RandomGearQualityLimit);
}

// The store key of a named PvP item: its equipment slot, the first one not yet taken of a pair (rings, trinkets,
// one-handed weapons); -1 when the item has no equipment slot
int KeyOf(Player* bot, ItemTemplate const* proto, std::set<uint8> const& taken)
{
    std::vector<uint8> candidates;
    switch (proto->InventoryType)
    {
        case INVTYPE_FINGER:
            candidates = {EQUIPMENT_SLOT_FINGER1, EQUIPMENT_SLOT_FINGER2};
            break;
        case INVTYPE_TRINKET:
            candidates = {EQUIPMENT_SLOT_TRINKET1, EQUIPMENT_SLOT_TRINKET2};
            break;
        case INVTYPE_WEAPON:
            candidates = {EQUIPMENT_SLOT_MAINHAND, EQUIPMENT_SLOT_OFFHAND};
            break;
        default:
            candidates = {bot->FindEquipSlot(proto, NULL_SLOT, true)};
            break;
    }

    for (uint8 const slot : candidates)
        if (slot < EQUIPMENT_SLOT_END && !taken.contains(slot))
            return slot;

    return -1;
}

// pvpset <bot> [<tier>|items <entry>,..] (loadouts WLO5b, test-only, a lab's): the bot's PvP set (loadout store set 1,
// key = the slot) made the catalogue's loadout of a tier (the start of its name; none: the base tier) or the named
// entries, through the ladder's grant (Loadout::GrantPvpSet, WLO7: an equal item kept, every other one replaced or
// discarded). Refused while the bot wears its PvP set (rows of sets 2-3). `FIXTURE pvpset <bot>: ok|error, set 1 items
// <n held> <tier|items> slots=<key>:<entry>,..[ refused=<key>:<why>,..]`
void PvpSet(ChatHandler* handler, Player* bot, std::string const& rest)
{
    if (!LabCopyMgr::IsLabServer())
    {
        handler->PSendSysMessage("FIXTURE pvpset {}: error, test-only: only on a lab server", bot->GetName());
        return;
    }

    if (LoadoutStore::WearsPvpSet(bot->GetGUID().GetCounter()))
    {
        handler->PSendSysMessage("FIXTURE pvpset {}: error, the bot wears its PvP set (rows of set 2 or 3)",
                                 bot->GetName());
        return;
    }

    std::vector<std::pair<uint8, uint32>> picks;  // key, entry
    std::string label = "items";
    if (rest.starts_with("items"))
    {
        std::set<uint8> taken;
        std::string list = rest.substr(5);
        std::replace(list.begin(), list.end(), ',', ' ');
        std::istringstream words(list);
        for (uint32 entry = 0; words >> entry;)
        {
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
            int const key = proto ? KeyOf(bot, proto, taken) : -1;
            if (key < 0)
            {
                handler->PSendSysMessage("FIXTURE pvpset {}: error, item {} has {}", bot->GetName(), entry,
                                         proto ? "no free equipment slot" : "no template");
                return;
            }

            taken.insert(uint8(key));
            picks.emplace_back(uint8(key), entry);
        }
    }
    else
    {
        PvpTestShop::Loadout loadout{};
        if (!PvpTestShop::Instance().PreviewLoadout(bot, rest, loadout, label))
        {
            handler->PSendSysMessage("FIXTURE pvpset {}: error, PvP gear is off or has no tier '{}'", bot->GetName(),
                                     rest);
            return;
        }

        for (uint8 slot = 0; slot < PvpTestShop::SlotCount; ++slot)
            if (loadout[slot].Item)
                picks.emplace_back(slot, loadout[slot].Item);
    }

    if (picks.empty())
    {
        handler->PSendSysMessage("FIXTURE pvpset {}: error, {} gives no item the bot can use", bot->GetName(), label);
        return;
    }

    std::array<uint32_t, LoadoutStoreRules::SLOTS> wanted{};
    for (auto const& [key, entry] : picks)
        wanted[key] = entry;

    Loadout::PvpGrant const grant = Loadout::GrantPvpSet(bot, wanted);
    // no "refused" word in an ok reply: the scenario runner fails a setup reply that names one
    std::string const reply = Acore::StringFormat("FIXTURE pvpset {}: {}, set 1 items {} {} slots={}{}", bot->GetName(),
                                                  grant.refused.empty() ? "ok" : "error", grant.held, label,
                                                  grant.slots.empty() ? "none" : grant.slots,
                                                  grant.refused.empty() ? "" : " refused=" + grant.refused);
    LOG_INFO("playerbots", "Loadout fixture (test-only): {}", reply);
    handler->SendSysMessage(reply);
}

// The arena team of the slot left: its captaincy to another member first, a team of one disbanded; true when left.
// A slot naming a team the manager does not hold is cleared too: the player's own field is what
// PvpCatalogue::IsLadderBot reads (WLO7b's "stale" ids on lab9 were the honor points read as a fourth slot: WLO7c)
bool LeaveTeam(Player* player, uint8 slot)
{
    uint32 const teamId = player->GetArenaTeamId(slot);
    ArenaTeam* const team = teamId ? sArenaTeamMgr->GetArenaTeamById(teamId) : nullptr;
    if (!team)
    {
        if (!teamId)
            return false;

        for (uint32 field = 0; field < ARENA_TEAM_END; ++field)
            player->SetArenaTeamInfoField(slot, ArenaTeamInfoType(field), 0);
        return true;
    }

    if (team->GetMembersSize() <= 1)
    {
        team->Disband(nullptr);
        delete team;
        return true;
    }

    if (team->GetCaptain() == player->GetGUID())
        for (ArenaTeamMember const& member : team->GetMembers())
            if (member.Guid != player->GetGUID())
            {
                team->SetCaptain(member.Guid);
                break;
            }

    team->DelMember(player->GetGUID(), true);
    return true;
}

// team <bot> <mate>[,<mate>..] | leave (loadouts WLO7, test-only, a lab's): the bot and its mates (online bots, 2, 3
// or 5 together) leave their teams of that size and found `wlo<bot><n>`, the bot its captain; a ladder bot among them
// (a random bot at the maximum level) gets its PvP set by the ladder's grant at once, as at a login. `leave`: the bot
// leaves every arena team (it is no ladder bot then). `FIXTURE team <bot>: ok|error, <n>v<n> '<name>' members
// <a>,<b>,.. granted <k>` or `.., left <k>`
void Team(ChatHandler* handler, Player* bot, std::string const& rest)
{
    if (!LabCopyMgr::IsLabServer())
    {
        handler->PSendSysMessage("FIXTURE team {}: error, test-only: only on a lab server", bot->GetName());
        return;
    }

    if (rest == "leave")
    {
        uint32 left = 0;
        // The three real slots: the core's fourth (MAX_ARENA_SLOT 4) reads and would clear the honor points
        for (uint8 slot = 0; slot < LoadoutGrantRules::ARENA_TEAM_SLOTS; ++slot)
            left += LeaveTeam(bot, slot) ? 1 : 0;

        handler->PSendSysMessage("FIXTURE team {}: ok, left {}", bot->GetName(), left);
        return;
    }

    std::vector<Player*> members{bot};
    std::string list = rest;
    std::replace(list.begin(), list.end(), ',', ' ');
    std::istringstream words(list);
    for (std::string name; words >> name;)
    {
        Player* const mate = ObjectAccessor::FindPlayerByName(name, true);
        if (!mate || !PlayerbotsMgr::instance().GetPlayerbotAI(mate) ||
            std::find(members.begin(), members.end(), mate) != members.end())
        {
            handler->PSendSysMessage("FIXTURE team {}: error, {} is not another online bot", bot->GetName(), name);
            return;
        }

        members.push_back(mate);
    }

    uint8 const type = uint8(members.size());
    if (type != ARENA_TYPE_2v2 && type != ARENA_TYPE_3v3 && type != ARENA_TYPE_5v5)
    {
        handler->PSendSysMessage("FIXTURE team {}: error, a team has 2, 3 or 5 members, not {}", bot->GetName(), type);
        return;
    }

    uint8 const slot = ArenaTeam::GetSlotByType(type);
    for (Player* member : members)
        LeaveTeam(member, slot);

    std::string const name = "wlo" + bot->GetName() + std::to_string(type);
    if (ArenaTeam* const old = sArenaTeamMgr->GetArenaTeamByName(name))
    {
        old->Disband(nullptr);
        delete old;
    }

    ArenaTeam* const team = new ArenaTeam();
    if (!team->Create(bot->GetGUID(), type, name, 0, 0, 0, 0, 0))
    {
        delete team;
        handler->PSendSysMessage("FIXTURE team {}: error, team '{}' not created", bot->GetName(), name);
        return;
    }

    sArenaTeamMgr->AddArenaTeam(team);
    std::string names = bot->GetName();
    for (size_t i = 1; i < members.size(); ++i)
    {
        if (!team->AddMember(members[i]->GetGUID()))
        {
            team->Disband(nullptr);
            delete team;
            handler->PSendSysMessage("FIXTURE team {}: error, {} could not join '{}'", bot->GetName(),
                                     members[i]->GetName(), name);
            return;
        }

        names += "," + members[i]->GetName();
    }

    uint32 granted = 0;
    for (Player* member : members)
        granted += PvpTestShop::Instance().GrantLadderSet(member, "team") ? 1 : 0;

    std::string const reply = Acore::StringFormat("FIXTURE team {}: ok, {}v{} '{}' members {} granted {}",
                                                  bot->GetName(), type, type, name, names, granted);
    LOG_INFO("playerbots", "Loadout fixture (test-only): {}", reply);
    handler->SendSysMessage(reply);
}

// honor <bot> picks <n> | short (loadouts WLO6b, test-only): the wallet from the bot's own PvP buy pick, so a scenario
// names no price. `picks <n>`: the honor and arena points of the first <n> picks of a purse that holds <n>, so the
// pick then holds those <n>: the full wallet (the caps), else honor alone (the honor vendors stand side by side in the
// capitals, the arena points' do not), lowered below the dearest pick until <n> cheaper ones fit; `short`: arena points
// 0 and honor 1 below the cheapest pick, lowered until the pick is empty. Set the gold first (the pick pays it too).
// One `FIXTURE check <bot>: ok|gap, ..` row: ok when the pick holds <n> items (`short`: none, after a pick at the
// caps), gap otherwise (a level no catalogue item reaches, or no purse that holds <n>)
void HonorFromPick(ChatHandler* handler, Player* bot, uint32 wanted, bool shortOf)
{
    constexpr uint32 HONOR_CAP = 75000;
    constexpr uint32 ARENA_CAP = 10000;
    uint32 const guid = bot->GetGUID().GetCounter();
    bot->SetHonorPoints(HONOR_CAP);
    bot->SetArenaPoints(shortOf ? 0 : ARENA_CAP);
    Loadout::RefreshBuyPick(bot);
    std::vector<LoadoutRules::BuyChoice> const full = Loadout::BuyPickOf(guid);
    std::vector<LoadoutRules::BuyChoice> picks = full;
    for (uint32 round = 0; round < 64 && !picks.empty() && (shortOf || picks.size() < wanted); ++round)
    {
        auto const [cheapest, dearest] = std::minmax_element(
            picks.begin(), picks.end(), [](LoadoutRules::BuyChoice const& a, LoadoutRules::BuyChoice const& b)
            { return a.cost.honor < b.cost.honor; });
        uint32 const above = shortOf ? cheapest->cost.honor : dearest->cost.honor;
        if (bot->GetArenaPoints())
            bot->SetArenaPoints(0);
        else
            bot->SetHonorPoints(above ? above - 1 : 0);
        Loadout::RefreshBuyPick(bot);
        picks = Loadout::BuyPickOf(guid);
    }

    if (!shortOf)
    {
        uint32 honor = 0;
        uint32 points = 0;
        for (size_t i = 0; i < picks.size() && i < wanted; ++i)
        {
            honor += picks[i].cost.honor;
            points += picks[i].cost.arenaPoints;
        }
        bot->SetHonorPoints(honor);
        bot->SetArenaPoints(points);
        Loadout::RefreshBuyPick(bot);
        picks = Loadout::BuyPickOf(guid);
    }

    bool const ok = !full.empty() && (shortOf ? picks.empty() : picks.size() == wanted);
    std::string listed;
    for (LoadoutRules::BuyChoice const& pick : shortOf ? full : picks)
        listed += Acore::StringFormat("{}{}@{} {}h/{}a/{}c v{}", listed.empty() ? "" : ",", pick.entry, pick.slot,
                                      pick.cost.honor, pick.cost.arenaPoints, pick.cost.gold, pick.vendor);
    std::string const reply = Acore::StringFormat(
        "FIXTURE check {}: {}, honor {} arena points {} picks {} (asked {}) {}{}", bot->GetName(), ok ? "ok" : "gap",
        bot->GetHonorPoints(), bot->GetArenaPoints(), picks.size(), shortOf ? "short" : std::to_string(wanted),
        shortOf ? "at the caps " : "", listed.empty() ? "none" : listed);
    LOG_INFO("playerbots", "Loadout fixture (test-only): {}", reply);
    handler->SendSysMessage(reply);
}

// honor <bot> <honor> [<arena points>] (loadouts WLO6a, test-only, a lab's): the bot's honor points, and its arena
// points when given, set to those values (the PvP buy pick's wallet). `FIXTURE honor <bot>: ok, honor <n> arena points
// <n>`. `picks <n>` and `short`: HonorFromPick
void Honor(ChatHandler* handler, Player* bot, std::string const& rest)
{
    if (!LabCopyMgr::IsLabServer())
    {
        handler->PSendSysMessage("FIXTURE honor {}: error, test-only: only on a lab server", bot->GetName());
        return;
    }

    std::istringstream words(rest);
    uint32 honor = 0;
    uint32 points = bot->GetArenaPoints();
    if (rest == "short" || rest.rfind("picks ", 0) == 0)
    {
        uint32 wanted = 0;
        if (rest != "short" && (!(std::istringstream(rest.substr(6)) >> wanted) || !wanted))
        {
            handler->PSendSysMessage("FIXTURE honor {}: error, usage honor <bot> picks <n> (n from 1)", bot->GetName());
            return;
        }
        HonorFromPick(handler, bot, wanted, rest == "short");
        return;
    }
    if (!(words >> honor))
    {
        handler->PSendSysMessage(
            "FIXTURE honor {}: error, usage honor <bot> <honor> [<arena points>] | picks <n> | short", bot->GetName());
        return;
    }

    words >> points;
    bot->SetHonorPoints(honor);
    bot->SetArenaPoints(points);
    std::string const reply = Acore::StringFormat("FIXTURE honor {}: ok, honor {} arena points {}", bot->GetName(),
                                                  bot->GetHonorPoints(), bot->GetArenaPoints());
    LOG_INFO("playerbots", "Loadout fixture (test-only): {}", reply);
    handler->SendSysMessage(reply);
}

void Show(ChatHandler* handler, Player* bot)
{
    uint32 const cls = bot->getClass();
    std::map<uint8, uint32> tabs = AiFactory::GetPlayerSpecTabs(bot);
    std::set<uint32> const owned = OwnedKeys(bot);
    int best = -1;
    uint32 bestScore = 0;
    for (uint32 i = 0; i < SpecCount(cls); ++i)
    {
        uint32 score = 0;
        for (uint32 key : ShapeOf(cls, i, bot->GetLevel()).keys)
            score += owned.count(key);
        if (score > bestScore)
        {
            bestScore = score;
            best = int(i);
        }
    }
    Slots const slots = SlotsOf(bot);
    handler->PSendSysMessage(
        "FIXTURE show {}: class={} level={} tab={} name={} tabs={}/{}/{} free={} spent={} "
        "specno={} filled={} empty={}",
        bot->GetName(), cls, bot->GetLevel(), uint32(AiFactory::GetPlayerSpecTab(bot)),
        AiFactory::GetPlayerSpecName(bot), tabs[0], tabs[1], tabs[2], bot->GetFreeTalentPoints(), SpentPoints(bot),
        best, SlotList(slots.filled), SlotList(slots.empty));
}

// The verdict a scenario reads from the console reply: error (a plain failure), gap (the bot lacks what defines the
// spec at its level or the expansion limit holds points back: input for class combat, listed, not failed), else ok
void Check(ChatHandler* handler, Player* bot, std::string const& name, bool gear)
{
    uint32 const cls = bot->getClass();
    uint32 const level = bot->GetLevel();
    int const specNo = SpecNoOf(cls, name);
    std::vector<std::string> errors;
    std::vector<std::string> gaps;
    std::ostringstream facts;
    if (specNo < 0)
        errors.push_back("no spec '" + name + "' for the class");
    else if (level < 10)
        errors.push_back("level below 10 has no spec");
    else
    {
        SpecShape const shape = ShapeOf(cls, specNo, level);
        uint32 const tab = AiFactory::GetPlayerSpecTab(bot);
        uint32 const spent = SpentPoints(bot);
        uint32 const free = bot->GetFreeTalentPoints();
        uint32 const budget = level - 9;
        facts << "spec " << sPlayerbotAIConfig.PremadeSpecName[cls][specNo] << " tab " << tab << " want " << shape.tab
              << " spent " << spent << " free " << free << " budget " << budget;
        if (tab != shape.tab)
            errors.push_back("printed tab " + std::to_string(tab) + " is not the spec's " + std::to_string(shape.tab));
        if (spent + free != budget)
            errors.push_back("spent " + std::to_string(spent) + " + free " + std::to_string(free) +
                             " is not the budget " + std::to_string(budget));
        else if (free > 0)
        {
            std::string const why = "free points " + std::to_string(free) + " unspent";
            if (sPlayerbotAIConfig.LimitTalentsExpansion && level < 80)
                gaps.push_back(why + " (expansion limit)");
            else
                errors.push_back(why);
        }
        if (shape.hasDefining && !OwnedKeys(bot).count(shape.definingKey))
            gaps.push_back("spec-gap: the defining talent (row " + std::to_string((shape.definingKey >> 8) & 0xFF) +
                           " of tab " + std::to_string(shape.tab) + ") is not owned at level " + std::to_string(level));
    }
    if (gear)
    {
        Slots const slots = SlotsOf(bot);
        facts << " filled " << slots.filled.size() << " empty " << SlotList(slots.empty);
        if (!slots.emptyHard.empty())
            errors.push_back("empty slots a bot of the level can fill: " + SlotList(slots.emptyHard));
    }
    std::string const word = !errors.empty() ? "error" : (!gaps.empty() ? "gap" : "ok");
    std::ostringstream out;
    out << "FIXTURE check " << bot->GetName() << ": " << word << ", level " << level << " " << facts.str();
    for (std::string const& item : errors)
        out << "; " << item;
    for (std::string const& item : gaps)
        out << "; " << item;
    handler->SendSysMessage(out.str());
}
}  // namespace

bool HandleCommand(ChatHandler* handler, char const* args)
{
    std::istringstream in(args ? args : "");
    std::string verb;
    std::string botName;
    in >> verb >> botName;
    std::string rest;
    std::getline(in, rest);
    rest.erase(0, rest.find_first_not_of(' '));
    size_t const last = rest.find_last_not_of(" \r\n");
    rest.erase(last == std::string::npos ? 0 : last + 1);

    if (verb.empty() || botName.empty())
    {
        handler->SendErrorMessage(
            "Usage: playerbots fixture spec <bot> <name>|list | spells <bot> | gear <bot> | "
            "show <bot> | check <bot> <name> [gear] | pvpset <bot> [<tier>|items <entry>,..] | honor <bot> <honor> "
            "[<arena points>] | honor <bot> picks <n>|short | team <bot> <mate>,..|leave");
        return false;
    }
    Player* bot = ObjectAccessor::FindPlayerByName(botName, true);
    if (!bot || !PlayerbotsMgr::instance().GetPlayerbotAI(bot))
    {
        handler->SendErrorMessage("FIXTURE {}: error, {} is not an online bot", verb, botName);
        return false;
    }

    if (verb == "spec" && !rest.empty())
        Spec(handler, bot, rest);
    else if (verb == "spells")
        Spells(handler, bot);
    else if (verb == "gear")
        Gear(handler, bot);
    else if (verb == "pvpset")
        PvpSet(handler, bot, rest);
    else if (verb == "honor")
        Honor(handler, bot, rest);
    else if (verb == "team" && !rest.empty())
        Team(handler, bot, rest);
    else if (verb == "show")
        Show(handler, bot);
    else if (verb == "check" && !rest.empty())
    {
        bool gear = false;
        if (EndsWith(rest, " gear"))
        {
            gear = true;
            rest.erase(rest.size() - 5);
        }
        Check(handler, bot, rest, gear);
    }
    else
    {
        handler->SendErrorMessage(
            "Usage: playerbots fixture spec <bot> <name>|list | spells <bot> | gear <bot> | "
            "show <bot> | check <bot> <name> [gear] | pvpset <bot> [<tier>|items <entry>,..] | honor <bot> <honor> "
            "[<arena points>] | honor <bot> picks <n>|short | team <bot> <mate>,..|leave");
        return false;
    }
    return true;
}
}  // namespace Fixture
