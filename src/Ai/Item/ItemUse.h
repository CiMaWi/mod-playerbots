/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ITEMUSE_H
#define _PLAYERBOT_ITEMUSE_H

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "BuffEnd.h"
#include "GlyphRules.h"
#include "ItemUseRules.h"
#include "ItemUseTypes.h"

class GameObject;
class Item;
class Player;
class PlayerbotAI;
class Spell;
class Unit;
class WorldPacket;
struct Position;

// The use path (item-use plan WI3, INTERFACE.md 2.2): one function checks a use, one place builds the packet, and the
// game's own handler casts it, as a client's packet would be (C10). Every request that Use takes ends in one ItemUse
// row. Check, Use and the request builders run on the bot's map thread only (C3); they decide nothing about when.
namespace ItemUse
{
// The first cause that refuses the request, Cause::None when the bot may use it; ends with the engine's CheckCast
// with the cast item (engine: its SpellCastResult for Cause::Engine). Sends nothing, writes no row
Cause Check(Player* bot, Request const& request, std::uint32_t* engine = nullptr);
// Check, then the packet to the game's handler. An instant use writes its row now (Used or Refused); a use with a
// cast time or a channel returns Pending and writes its row at its end, used or interrupted (Update). Such a use of a
// bot that still moves after the stop sends nothing: Refused with Cause::Moving, a row only for the test
// (refused:stale_move for every caller when its walk has ended). A bot under the test constraint nouse makes no
// request but the test's: Refused with Cause::None, no row
UseResult Use(Player* bot, Request const& request);
// The test's nouse: false when the bot makes no request of its own (every caller but test). No row; the old builders
// ask it first, so a nouse bot reaches none of their side effects (a stop, the eating time, a line to a master)
bool Allowed(Player* bot, Caller caller);
// Lane 2's ready test (WI15a, ItemUsable): CheapCheck over the bot view Check takes, on the bot itself and with busy
// left to Check; true when only target causes are left (ItemUsableRules.h ReadyCause). Writes no row; map thread
bool ReadyNow(Player* bot, Record const& record, Item* item);
// The cooldown left of a use, the one Check refuses as not_ready: the spell's, the item's and the own one, 0 when
// ready. itemEntry 0: no item. Map thread
std::uint32_t CooldownLeftMs(Player* bot, std::uint32_t spellId, std::uint32_t itemEntry);

Request OnSelf(Item* item, Caller caller);
Request OnUnit(Item* item, Unit* target, Caller caller);
Request OnItem(Item* item, Item* target, Caller caller);
// The item the other player of the bot's trade does not trade (an enchant through the trade window)
Request OnTradeSlot(Item* item, Caller caller);
Request AtSpot(Item* item, Position const& spot, Caller caller);
Request OnObject(Item* item, GameObject* target, Caller caller);
// WI21c: a click on a group object another member placed (a feast, a soulwell, a refreshment table, a ritual):
// CMSG_GAMEOBJ_USE to the game's handler, one row (<caller>:used with the object's entry and its spell, or
// <caller>:refused:range when it is gone or out of reach). Under the test's nouse no click and no row. Map thread
UseResult UseObject(Player* bot, GameObject* object, Caller caller);
// The piece worn in the equipment slot (a trinket, boots, gloves with a tinker); the record's shape decides the target
Request Worn(Player* bot, std::uint8_t slot, Caller caller);

// WI22d, WI.18: a socket request. The piece (worn or in the bags) and per socket the gem item to put in, 0: the socket
// stays as it is
struct SocketRequest
{
    std::uint64_t pieceGuid{0};
    std::array<std::uint64_t, 3> gemGuid{};
    Caller caller{Caller::Buff};
};
// The first cause that refuses it, Cause::None when the bot may send it; the handler's silent refusals are asked here
// (a gem for no socket, a meta gem against a normal one, one gem item twice). Writes no row
Cause CheckSocket(Player* bot, SocketRequest const& request);
// CheckSocket, then CMSG_SOCKET_GEMS to the game's handler, as a client sends it (C10). One ItemUse row with the first
// gem's entry: used when every named socket holds its gem's enchant after, else refused:<cause> or refused:handler.
// Instant, no pending state; a nouse bot sends none but the test's (no row)
UseResult Socket(Player* bot, SocketRequest const& request);

// VL22, world thread: the row of a use on a piece of the stored PvP set, which no packet reaches
// (Loadout::QueueSetUpgrade): used, or refused by the cause
void NoteStoredUse(Player* bot, Caller caller, Cause cause, std::uint32_t entry, std::uint32_t spellId);

// The console's "auto" (playerbots item ahead): what is ahead comes from the live signals again
constexpr std::uint8_t AHEAD_AUTO = 0xFF;

// WI22b: the slot of a buff use that names the bot itself (a piece's slot is 0, the head, up)
constexpr std::uint8_t BUFF_SELF = 0xFF;

// Economy EC62b: a buff use that is no glyph's
constexpr std::uint8_t NO_GLYPH = 0xFF;

// WI8a: one buff the strategy picked and has not used yet
struct BuffUse
{
    std::uint64_t itemGuid{0};
    std::uint32_t entry{0};
    std::uint8_t slot{BUFF_SELF};  // BUFF_SELF: the bot itself; else the equipment slot of the piece (head = 0)
    // WI22d: a socket request's gem items per socket; itemGuid is then the piece, entry the first gem
    std::array<std::uint64_t, 3> gems{};
    bool coat{false};  // a coating for the weapon in the slot
    // VL22: the low guid of a piece of the stored PvP set under that slot's key, 0: a worn piece
    std::uint32_t storedPiece{0};

    std::uint8_t glyphSlot{NO_GLYPH};  // economy EC62b: a glyph's slot

    bool Socket() const { return gems[0] || gems[1] || gems[2]; }
};

// WI8a: the buff strategy's state (UseBuffsStrategy.cpp; the bot's map thread only)
struct BuffState
{
    std::vector<BuffUse> queue;  // the picks still to use, in use order (the buff food last)
    std::uint64_t signature{0};  // the bags' buffs and the held auras when they were read last
    std::uint32_t checkedMs{0};  // when bags and auras were read last
    std::uint32_t triedMs{0};    // when the queue's next pick was asked last
    std::uint32_t queuedMs{0};   // when the queue was filled
    std::uint32_t mealMs{0};     // when the last buff meal began (BUFF_MEAL_MS long), 0 none
    std::uint32_t seenSerial{0};
    bool seenMatch{false};  // it stood in a battleground or an arena, where BuffBot::slows holds
    std::uint8_t seenAhead{0};
    // economy EC62b: the held glyphs left in the bags and why, as their rows last said it
    std::vector<std::pair<std::uint32_t, GlyphRules::HeldFor>> glyphSkips;
    bool started{false};
};

struct DemandCache;  // WI9a: ItemDemand.h

// WI10b: one of a bot's last uses, for the `items` topic (BridgeBotState.h); every use's row also writes one
constexpr std::size_t LAST_USES = 6;
struct LastUse
{
    std::uint32_t entry{0};
    std::uint32_t spellId{0};
    std::uint32_t atMs{0};  // getMSTime() when the row was written
    std::string result;     // the row's result word ("used", "refused:<cause>", ...)
};

// A timed use between its start and its row (at most one per bot; PlayerbotAI::botItems); WI8a: the buff strategy's
// state and the console's Ahead, both written on the bot's map thread; WI9a: the demand answer (ItemDemand.h)
constexpr std::uint8_t HOLD_NONE = 0xFF;

struct BotItems
{
    PendingUse pending;
    PendingSigns signs;
    std::uint64_t itemGuid{0};
    std::uint32_t kind{0};
    float startX{0.0f};
    float startY{0.0f};
    bool cancelLooked{false};
    bool active{false};
    // PW23, the bound's trace row: the last Update (0: none yet), its gap to the one before, the largest gap
    std::uint32_t lastUpdateMs{0};
    std::uint32_t lastGapMs{0};
    std::uint32_t maxGapMs{0};
    std::uint8_t aheadTest{AHEAD_AUTO};  // an Ahead (ItemBuffRules.h) the console set, AHEAD_AUTO: none
    std::uint32_t aheadSerial{0};        // counts the console's ahead orders: each makes the picker run again
    BuffState buffs;
    BuffEnds buffEnds;  // economy 3 EF4: what the last long buffs of items ended by, for the picker's rows
    std::shared_ptr<DemandCache> demand;      // made on first ask
    std::array<LastUse, LAST_USES> lastUses;  // a ring: lastHead is the next slot to write; not persisted
    std::uint8_t lastHead{0};
    std::uint8_t lastCount{0};
    // WI26: the item handler's first failure answer (SMSG_CAST_FAILED or SMSG_INVENTORY_CHANGE_FAILURE) while Use
    // calls it; armed only inside that call (PlayerbotAI::HandleBotOutgoingPacket), read on a refused:handler row
    bool handlerArmed{false};
    std::uint16_t handlerOpcode{0};
    std::uint32_t handlerSpell{0};
    std::uint8_t handlerResult{0};
    // WI21d: the group's rest hold or set-out wait (NoteGroupHold, the groups' code): when it was noted last, and per
    // group object kind the place verdict written in the present hold (HOLD_NONE: none)
    std::uint32_t holdMs{0};
    std::array<std::uint8_t, 4> holdNoted{HOLD_NONE, HOLD_NONE, HOLD_NONE, HOLD_NONE};
};

// WI10b: what the bot carries (bags and worn) that has a use effect of a known kind, one entry per item; one read walks
// the bags once, for a topic's answer and never for a tick. The bot's map thread, or the world thread while the map
// threads wait. cooldownMs: the use spell's cooldown left
struct UsableItem
{
    std::uint32_t entry{0};
    std::uint32_t count{0};
    std::uint32_t spellId{0};
    std::uint8_t kind{0};  // a Kind (ItemUseKinds.h)
    std::uint32_t cooldownMs{0};
};
std::vector<UsableItem> ListUsable(Player* bot);

bool Pending(Player* bot);
// The bot's last use (of the item, 0: any), by its row, was interrupted
bool LastInterrupted(Player* bot, std::uint32_t entry = 0);
// The bot's map thread, from its AI update while BotWork::ItemTimed is set: ends a pending use with its row when
// the engine cast it, cancelled it, ended it or the bound passed
void Update(PlayerbotAI* botAI, Player* bot, std::uint32_t nowMs);
// A pending use ends at once with the event's row (the bot logs out)
void EndPending(PlayerbotAI* botAI, Player* bot, UseEvent event);
// The engine's spell hooks (AllSpellScript, the caster's map thread): note a pending use's cast or cancel; free while
// no use is pending anywhere
void OnSpellCast(Spell const* spell, Unit* caster);
void OnSpellCastCancel(Spell const* spell, Unit* caster);
// WI26: the bot's outgoing packets (PlayerbotAI::HandleBotOutgoingPacket): the item handler's first failure answer
// (SMSG_CAST_FAILED or SMSG_INVENTORY_CHANGE_FAILURE) to the use Use is making, noted only while that call arms it
void NoteHandlerAnswer(BotItems* items, WorldPacket const& packet);

// The console's order (playerbots item use): parsed on the world thread, resolved and used on the bot's map thread
enum class OrderTarget : std::uint8_t
{
    Shape,         // no target word: the record's shape decides
    Self,          // self
    Unit,          // unit <player name>
    Creature,      // creature <entry>: the nearest of that template within 100 yd
    Item,          // item <slot>: one of the bot's worn pieces
    Spot,          // at <x> <y> <z>: a spot on the bot's map
    SpotCreature,  // at creature <entry>: the spot where the nearest of that template stands
    Object         // object <entry>: the nearest game object of that template within 100 yd
};

struct Order
{
    std::uint32_t entry{0};
    std::uint8_t slot{SLOT_BAGS};  // slot <slot>: the worn piece instead of an entry
    OrderTarget target{OrderTarget::Shape};
    std::string unitName;
    std::uint32_t creatureEntry{0};
    std::uint32_t objectEntry{0};
    std::uint8_t itemSlot{SLOT_BAGS};
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
    bool dead{false};
    std::uint32_t postedMs{0};
    // WI8a: playerbots item ahead: no use, the bot's Ahead (an Ahead's number or AHEAD_AUTO) is set instead
    bool setsAhead{false};
    std::uint8_t ahead{AHEAD_AUTO};
};

// Any thread: queues the order and sets the bot's work bit (BotWork::ItemOrder)
void PostOrder(PlayerbotAI* botAI, std::uint64_t botGuid, Order order);
// The bot's map thread, from its AI update while the bit is set: uses the bot's waiting orders in their order; an
// order older than a minute is dropped with a log line
void TakeOrders(PlayerbotAI* botAI, Player* bot);
}  // namespace ItemUse

#endif
