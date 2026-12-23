/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GUILDBANKVISIT_H
#define _PLAYERBOT_GUILDBANKVISIT_H

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "Define.h"
#include "GuildBankRules.h"
#include "ObjectGuid.h"
#include "Visit.h"

class Item;
class Player;
class PlayerbotAI;
class WorldPacket;

// The visit of a guild vault (guilds WGU2b): the bot puts in what a guildmate could use and the vendor would get, then
// takes what it uses itself now (GuildBankRules.h). It asks as a client does, by packets the world thread answers
// (PlayerbotHolder::HandleBotPackets); the core shows a bank's contents to no one else.
//
// A move is three packets in one drain: the tab's list, the move, the list again. The bags are read at each list, so
// nothing else of the bot's or of a guildmate's lies between the two readings, and the move counts by what changed
// (GuildBankRules::CompareMove). Its mark, its row and its feeds are written right there on the world thread, also when
// the visit ended meanwhile.
namespace BankMail
{
struct GuildBankTab
{
    bool view = false;
    bool deposit = false;
    int32 takes = 0;      // stacks the core still lets the bot take today; -1: no limit
    bool listed = false;  // `stacks` is what the bot saw last
    std::vector<GuildBankRules::TabStack> stacks;
};

enum class GuildBankQuestion : uint8
{
    None,
    Rights,  // the tabs and the rank's rights
    List,    // a tab's contents
    Move
};

// How a planned move went: the words of its row's reason
enum class GuildBankWord : uint8
{
    None,
    Unused,    // put: a guildmate could use it, the bot does not
    Outgrown,  // put: taken once, used no more
    Asked,     // put: its master asked for it
    OwnUse,    // take
    // Refused
    Bound,
    NoRight,
    Full,   // no tab the bot may put into has room
    Limit,  // the rank's stacks of the day are taken
    Space,  // no room in the bags
    Gone,   // the item is not where the plan saw it
    Core    // the core moved nothing and named no reason
};
constexpr std::array<std::string_view, 12> GUILD_BANK_WORDS = {
    "none", "unused", "outgrown", "asked", "own_use", "bound", "no_right", "full", "limit", "space", "gone", "core"};
constexpr bool IsRefusal(GuildBankWord word) { return word >= GuildBankWord::Bound; }

struct GuildBankMove
{
    bool take = false;
    uint32 entry = 0;
    uint32 units = 0;
    uint32 back = 0;      // put: of the units, those marked as taken
    uint32 itemGuid = 0;  // put: the bag stack's low guid
    uint8 tab = 0;
    uint8 slot = 0;  // take
    GuildBankWord word = GuildBankWord::None;
};

struct GuildBankAsk
{
    GuildBankQuestion what = GuildBankQuestion::None;
    uint32 stepTick = 0;  // the world tick (game time ms) it was queued in
    uint32 queuedMs = 0;
    uint8 tab = 0;
    bool answered = false;
    GuildBankMove move;
    bool begun = false;  // the list before the move came
    GuildBankRules::Units heldBefore;
    GuildBankRules::Units bankBefore;
};

enum class GuildBankStage : uint8
{
    Rights,
    List,
    Put,
    Take
};

struct GuildBankVisitData
{
    bool asked = false;  // a master's `gb`: only these items go in, nothing comes out
    ObjectGuid vault;    // asked: the vault the bot stands at
    GuildBankStage stage = GuildBankStage::Rights;
    uint8 nextTab = 0;
    std::vector<GuildBankMove> moves;  // planned once per stage, the done ones first
    std::size_t next = 0;
    uint32 put = 0;
    uint32 taken = 0;
    uint32 refused = 0;
};

struct GuildBankState
{
    // Known of the guild's bank
    uint32 guild = 0;
    uint8 tabs = 0;
    uint32 rightsMs = 0;  // when the rights were asked for last; 0: never
    std::array<GuildBankTab, 6> tab{};
    uint32 lookedUntil = 0;      // unix seconds: the bot looked into the bank on the day that ends then
    std::vector<uint32> stayed;  // entries that day's visits could not put in: no reason to come again
    bool peeking = false;        // a command reads: its answers belong to no question
    GuildBankAsk ask;
    GuildBankVisitData visit;
};

// The bot's own thread or the world thread
GuildBankState& GuildBankOf(PlayerbotAI* botAI);

// The bot's map thread, once per errand check: a tab is open to the bot and it has something to put in, or has not
// looked for something to take today. Asks for the rights when it does not know them; the next check has the answer
bool GuildBankOffers(PlayerbotAI* botAI);

std::optional<VisitSpot> GuildBankSpotNear(Player* bot, uint32 mapId, float x, float y, float z, float yards);
bool BeginGuildBankVisit(PlayerbotAI* botAI, VisitSpot const& spot);
// `gb`: the items into the bank at the vault the bot stands at; it tells its master of each what became of it
bool BeginGuildBankPut(PlayerbotAI* botAI, ObjectGuid vault, std::vector<Item*> const& items);

// The world thread, in the drain of the bot's session or inside a command: the core's answers
void NoteGuildBankAnswer(PlayerbotAI* botAI, WorldPacket const& packet);

// Every unit the character has on it and in its bank, by entry
GuildBankRules::Units UnitsHeld(Player const* bot);
}  // namespace BankMail

#endif
