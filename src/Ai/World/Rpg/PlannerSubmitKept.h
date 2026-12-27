/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PLANNERSUBMITKEPT_H
#define _PLAYERBOT_PLANNERSUBMITKEPT_H

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "BankMailTypes.h"
#include "GlyphRules.h"
#include "ItemMarketRules.h"

namespace AuctionIndex
{
struct Snapshot;  // AuctionIndexRules.h
}
namespace AuctionRules
{
struct Table;  // AuctionRules.h
}
namespace SkillPath
{
struct Path;  // SkillPathRules.h
}

namespace Planner
{
struct Snapshot;  // PlannerSnapshot.h

// What one goals submit answers once (logic cost LH13): it lives on GoalsInputsOf's stack, and the bot's readers find
// it through BotState::submit, on the submit's thread. Nothing in that call moves the bot's money, bags or mail, so its
// snapshot and market answer hold until it returns; outside it the pointer is null and every reader computes its own
struct SubmitKept
{
    // Item use's market answer at the typical prices (BuyListOf), and the published values it was computed from
    struct Market
    {
        bool known{false};
        float share{0.0f};
        std::uint32_t demandMs{0};  // DemandCache::builtMs: the makes the answer leaves out
        std::shared_ptr<AuctionIndex::Snapshot const> index;
        std::shared_ptr<AuctionRules::Table const> reference;
        std::vector<ItemUse::MarketWant> wants;
        std::vector<GlyphRules::Want> glyphs;
    };

    // The carried keeps were read in this submit (BankMail::ReadCarriedKeeps; the answer itself stands in the bot's
    // BankKnowledge), and what may have changed since: the values they were read from
    struct Carried
    {
        bool known{false};
        std::uint32_t leaveOut{0};
        SkillPath::Path const* path{nullptr};
        std::shared_ptr<AuctionRules::Table const> reference;
        std::shared_ptr<AuctionIndex::Snapshot const> index;
        std::optional<std::uint32_t> demandMs;  // DemandCache::builtMs; none: demand was not asked
        std::optional<bool> pressed;            // "should sell"; none: it was not asked
        std::vector<BankMail::WaitingUnits> mail;
    };

    Snapshot const& snapshot;
    Market market;
    Carried carried;
};

// Sets the bot's pointer for the scope of a submit
class SubmitScope
{
public:
    SubmitScope(SubmitKept*& pointer, Snapshot const& snapshot) : _pointer(pointer), _kept{snapshot, {}, {}}
    {
        _pointer = &_kept;
    }
    ~SubmitScope() { _pointer = nullptr; }
    SubmitScope(SubmitScope const&) = delete;
    SubmitScope& operator=(SubmitScope const&) = delete;

private:
    SubmitKept*& _pointer;
    SubmitKept _kept;
};
}  // namespace Planner

#endif
