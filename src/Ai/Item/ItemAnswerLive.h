/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ITEMANSWERLIVE_H
#define _PLAYERBOT_ITEMANSWERLIVE_H

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "Define.h"
#include "ItemAnswerRules.h"

class Item;
class PlayerbotAI;
struct ItemTemplate;

// Consolidation 4, CN20b: fills ItemAnswer::Input from a bot. It writes nothing: no carried keeps refreshed, no sale
// read, no bank knowledge. The bot's thread, or the world thread while no map thread runs
namespace ItemAnswer
{
// An entry with its random property: what one answer is about
using ItemKey = std::pair<uint32, int32>;

struct Reading
{
    Held held;
    std::uint32_t extra = 0;
    std::vector<Claimed> claims;
    std::array<Offer, 3> offers;
    RoomRules room;
    std::vector<Item*> stacks;  // the bags' stacks, then the bank's, in carried order

    // Views claims: valid while this reading lives
    Input AsInput() const { return {held, extra, claims, offers, room}; }
};

// One pass over the bags and the bank at construction; then one Read per item
class LiveReader
{
public:
    // onlyEntry: the pass finds this entry alone, for a question about one item; 0: all
    explicit LiveReader(PlayerbotAI* botAI, uint32 onlyEntry = 0);
    ~LiveReader();
    LiveReader(LiveReader const&) = delete;
    LiveReader& operator=(LiveReader const&) = delete;

    // The items in the bags and the bank
    std::vector<ItemKey> Keys() const;
    // extra: units not carried (loot, a reward, a lot); the item need not be held at all
    Reading Read(ItemKey const& key, std::uint32_t extra = 0);
    // The same without the offers and the room rules: what is held and what claims it. It never asks the item usage
    Reading ReadClaims(ItemKey const& key, std::uint32_t extra = 0);

    // Of an entry: the units a quest and the guild orders take, and those from the guild bank. No pass over the bags,
    // and no question to the bank rule, whose reader asks this
    static std::vector<Claimed> OwedOf(PlayerbotAI* botAI, uint32 entry);

private:
    struct State;
    std::unique_ptr<State> state;
};

// The word of the carried units of an entry; property 0: of all its variants together, open while one of them is. The
// guild bank's mark does not count (WordFor). why: set to the claim behind a word that is not open
Word LiveWordOf(PlayerbotAI* botAI, uint32 entry, int32 property, std::optional<Claim>* why = nullptr);
}  // namespace ItemAnswer

#endif
