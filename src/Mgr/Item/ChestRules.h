/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_CHESTRULES_H
#define PLAYERBOTS_CHESTRULES_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

// The chest rule (questing-3 QT41, QT.29): a chest a bot at work sees and can open is a loot target at once, no
// plan names it. Each chest is judged once per stay (the status the bot works in, from its start to its end) and,
// taken, tried once: one it could not reach or open is not walked to again in that stay. Player-free for the
// selftest (tests/chest-rules-selftest.cpp); the scan is AddChestLootAction, the ledger lives in LootObjectStack.
namespace ChestRules
{
constexpr std::size_t MAX_CHESTS = 32;     // the chests one stay remembers; a full ledger forgets its oldest
constexpr float SIGHT_CAP_YARDS = 150.0f;  // the quest executor's look: min(this, SightDistance)

// The chests of one stay: taken (a loot target), refused (no chest the rule takes, or one the bot cannot open) or
// left (taken, then not reached or not opened)
class Ledger
{
public:
    enum class State : std::uint8_t
    {
        Taken,
        Refused,
        Left
    };

    struct Entry
    {
        std::uint64_t chest = 0;
        State state = State::Taken;
    };

    // Starts the stay `stay` (0: the rule is off); a new stay forgets the last one's chests: true when it changed
    bool Begin(std::uint32_t stay)
    {
        if (stay == _stay)
            return false;
        _stay = stay;
        _chests.clear();
        return true;
    }

    std::uint32_t Stay() const { return _stay; }
    std::vector<Entry> const& Chests() const { return _chests; }
    bool Empty() const { return _chests.empty(); }

    // Judged in this stay: taken, refused or left
    bool Met(std::uint64_t chest) const { return Find(chest) != nullptr; }
    bool Taken(std::uint64_t chest) const { return Is(chest, State::Taken); }
    bool Left(std::uint64_t chest) const { return Is(chest, State::Left); }

    // The chest the entry gave way for (0: none), a taken one losing its standing
    std::uint64_t Take(std::uint64_t chest) { return Note(chest, State::Taken); }
    std::uint64_t Refuse(std::uint64_t chest) { return Note(chest, State::Refused); }

    // A taken chest the bot could not reach or open: left for the rest of the stay; false when it was not taken
    bool Leave(std::uint64_t chest)
    {
        Entry* entry = Find(chest);
        if (!entry || entry->state != State::Taken)
            return false;
        entry->state = State::Left;
        return true;
    }

private:
    Entry const* Find(std::uint64_t chest) const
    {
        auto const it =
            std::find_if(_chests.begin(), _chests.end(), [chest](Entry const& entry) { return entry.chest == chest; });
        return it == _chests.end() ? nullptr : &*it;
    }

    Entry* Find(std::uint64_t chest) { return const_cast<Entry*>(static_cast<Ledger const*>(this)->Find(chest)); }

    bool Is(std::uint64_t chest, State state) const
    {
        Entry const* entry = Find(chest);
        return entry && entry->state == state;
    }

    std::uint64_t Note(std::uint64_t chest, State state)
    {
        if (Entry* entry = Find(chest))
        {
            entry->state = state;
            return 0;
        }
        std::uint64_t forgotten = 0;
        if (_chests.size() >= MAX_CHESTS)
        {
            forgotten = _chests.front().state == State::Taken ? _chests.front().chest : 0;
            _chests.erase(_chests.begin());
        }
        _chests.push_back({chest, state});
        return forgotten;
    }

    std::uint32_t _stay = 0;
    std::vector<Entry> _chests;
};
}  // namespace ChestRules

#endif
