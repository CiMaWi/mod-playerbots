/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PVPTESTFIGHTTABLE_H
#define _PLAYERBOT_PVPTESTFIGHTTABLE_H

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

// The counters of the running open-world fights (PvP test bench VT13), game-free. Each fight has fixed slots of its
// own, found by the bot's guid through a hash of slot chains, so a guid of no fight costs one or two loads.
// Threads: Begin and End run on the world thread between two map updates; the Add calls run on any number of map
// threads. Checked offline by tests/pvp-fight-selftest.cpp.
class PvpTestFightTable
{
public:
    static constexpr std::size_t MaxFights = 40;
    static constexpr std::size_t MaxMembers = 10;
    static constexpr std::size_t NoFight = MaxFights;
    static constexpr std::size_t NoMember = MaxMembers;

    struct Totals
    {
        std::uint32_t Damage = 0;
        std::uint32_t Healing = 0;
        std::uint32_t KillingBlows = 0;
        std::uint32_t Deaths = 0;
    };

    // How a duel ended, as the duel-end hook saw it; the members in the order of Begin
    struct DuelEnd
    {
        bool Seen = false;
        std::size_t Winner = NoMember;
        std::size_t Loser = NoMember;
        std::uint32_t Type = 0;  // DuelCompleteType
    };

    PvpTestFightTable()
    {
        for (std::atomic<std::uint16_t>& head : _heads)
            head.store(NoSlot);

        for (Slot& slot : _slots)
            slot.Next.store(NoSlot);
    }

    PvpTestFightTable(PvpTestFightTable const&) = delete;
    PvpTestFightTable& operator=(PvpTestFightTable const&) = delete;

    // Takes a free fight for the members, the first sideASize of them on side A. NoFight: none is free, too many
    // members, or a member is in a fight already
    std::size_t Begin(std::vector<std::uint64_t> const& members, std::size_t sideASize)
    {
        if (members.empty() || members.size() > MaxMembers)
            return NoFight;

        std::size_t fight = 0;
        while (fight < MaxFights && _fights[fight].Used)
            ++fight;

        if (fight == MaxFights)
            return NoFight;

        for (std::uint64_t const guid : members)
        {
            if (!guid || Find(guid) != NoSlot)
                return NoFight;
        }

        _fights[fight].Used = true;
        _fights[fight].SideASize.store(sideASize, std::memory_order_relaxed);
        _fights[fight].Duel.store(0, std::memory_order_relaxed);
        _fights[fight].FirstHit.store(-1, std::memory_order_relaxed);
        for (std::size_t member = 0; member < members.size(); ++member)
        {
            std::size_t const index = fight * MaxMembers + member;
            Slot& slot = _slots[index];
            slot.Damage.store(0, std::memory_order_relaxed);
            slot.Healing.store(0, std::memory_order_relaxed);
            slot.Kills.store(0, std::memory_order_relaxed);
            slot.Deaths.store(0, std::memory_order_relaxed);
            slot.Guid.store(members[member], std::memory_order_relaxed);
            std::atomic<std::uint16_t>& head = _heads[Bucket(members[member])];
            slot.Next.store(head.load(std::memory_order_relaxed), std::memory_order_relaxed);
            // Release: a reader that finds the slot finds it complete
            head.store(static_cast<std::uint16_t>(index), std::memory_order_release);
        }

        _running.fetch_add(1, std::memory_order_release);
        return fight;
    }

    // Read the counters first: the next Begin may reset them
    void End(std::size_t fight)
    {
        if (fight >= MaxFights || !_fights[fight].Used)
            return;

        _running.fetch_sub(1, std::memory_order_release);
        for (std::size_t member = 0; member < MaxMembers; ++member)
            Unlink(fight * MaxMembers + member);

        _fights[fight].Used = false;
    }

    // One relaxed load: whether any fight runs
    bool Running() const { return _running.load(std::memory_order_relaxed) != 0; }

    Totals Get(std::size_t fight, std::size_t member) const
    {
        Totals totals;
        if (fight < MaxFights && member < MaxMembers)
        {
            Slot const& slot = _slots[fight * MaxMembers + member];
            totals.Damage = slot.Damage.load();
            totals.Healing = slot.Healing.load();
            totals.KillingBlows = slot.Kills.load();
            totals.Deaths = slot.Deaths.load();
        }

        return totals;
    }

    DuelEnd GetDuelEnd(std::size_t fight) const
    {
        DuelEnd end;
        std::uint32_t const packed = fight < MaxFights ? _fights[fight].Duel.load() : 0;
        if (packed & DuelSeen)
        {
            end.Seen = true;
            end.Type = (packed >> DuelTypeShift) & ByteMask;
            end.Winner = (packed >> DuelWinnerShift) & ByteMask;
            end.Loser = packed & ByteMask;
        }

        return end;
    }

    // The side of the first hit on the other side: 0 = A, 1 = B, -1 = none yet
    int FirstHit(std::size_t fight) const
    {
        return fight < MaxFights ? _fights[fight].FirstHit.load(std::memory_order_relaxed) : -1;
    }

    bool Has(std::uint64_t guid) const { return Find(guid) != NoSlot; }

    // Counts for the source only when both are in one fight, on opposite sides (damage, kill) or on one side (heal)
    void AddDamage(std::uint64_t source, std::uint64_t victim, std::uint32_t amount)
    {
        std::uint16_t const from = Find(source);
        if (from == NoSlot || !Opposed(from, Find(victim)))
            return;

        _slots[from].Damage.fetch_add(amount, std::memory_order_relaxed);
        std::atomic<int>& firstHit = _fights[from / MaxMembers].FirstHit;
        int none = -1;
        if (firstHit.load(std::memory_order_relaxed) == none)
            firstHit.compare_exchange_strong(none, static_cast<int>(SideOf(from)), std::memory_order_relaxed);
    }

    void AddHealing(std::uint64_t source, std::uint64_t receiver, std::uint32_t amount)
    {
        std::uint16_t const from = Find(source);
        if (from == NoSlot)
            return;

        std::uint16_t const to = Find(receiver);
        if (to != NoSlot && SameFight(from, to) && SideOf(from) == SideOf(to))
            _slots[from].Healing.fetch_add(amount, std::memory_order_relaxed);
    }

    void AddKill(std::uint64_t killer, std::uint64_t killed)
    {
        std::uint16_t const from = Find(killer);
        std::uint16_t const to = Find(killed);
        if (!Opposed(from, to))
            return;

        _slots[from].Kills.fetch_add(1, std::memory_order_relaxed);
        _slots[to].Deaths.fetch_add(1, std::memory_order_relaxed);
    }

    void SetDuelEnd(std::uint64_t winner, std::uint64_t loser, std::uint32_t type)
    {
        std::uint16_t const won = Find(winner);
        std::uint16_t const lost = Find(loser);
        if (won == NoSlot || lost == NoSlot || !SameFight(won, lost))
            return;

        _fights[won / MaxMembers].Duel.store(DuelSeen | (type << DuelTypeShift) |
                                             (static_cast<std::uint32_t>(won % MaxMembers) << DuelWinnerShift) |
                                             static_cast<std::uint32_t>(lost % MaxMembers));
    }

private:
    static constexpr std::size_t SlotCount = MaxFights * MaxMembers;
    static constexpr std::size_t BucketCount = 1024;
    static constexpr std::uint16_t NoSlot = 0xFFFF;
    static constexpr std::uint32_t DuelSeen = 0x80000000;
    static constexpr std::uint32_t DuelTypeShift = 16;
    static constexpr std::uint32_t DuelWinnerShift = 8;
    static constexpr std::uint32_t ByteMask = 0xFF;

    struct Slot
    {
        std::atomic<std::uint64_t> Guid{0};
        std::atomic<std::uint16_t> Next{0};
        std::atomic<std::uint32_t> Damage{0};
        std::atomic<std::uint32_t> Healing{0};
        std::atomic<std::uint32_t> Kills{0};
        std::atomic<std::uint32_t> Deaths{0};
    };

    struct Fight
    {
        bool Used = false;  // world thread only
        std::atomic<std::size_t> SideASize{0};
        std::atomic<std::uint32_t> Duel{0};
        std::atomic<int> FirstHit{-1};
    };

    static std::size_t Bucket(std::uint64_t guid)
    {
        return static_cast<std::size_t>(guid ^ (guid >> 32)) % BucketCount;
    }

    std::uint16_t Find(std::uint64_t guid) const
    {
        std::uint16_t index = _heads[Bucket(guid)].load(std::memory_order_acquire);
        while (index != NoSlot && _slots[index].Guid.load(std::memory_order_relaxed) != guid)
            index = _slots[index].Next.load(std::memory_order_relaxed);

        return index;
    }

    static bool SameFight(std::uint16_t first, std::uint16_t second)
    {
        return first / MaxMembers == second / MaxMembers;
    }

    std::size_t SideOf(std::uint16_t slot) const
    {
        return slot % MaxMembers < _fights[slot / MaxMembers].SideASize.load(std::memory_order_relaxed) ? 0 : 1;
    }

    bool Opposed(std::uint16_t from, std::uint16_t to) const
    {
        return from != NoSlot && to != NoSlot && SameFight(from, to) && SideOf(from) != SideOf(to);
    }

    void Unlink(std::size_t index)
    {
        std::uint64_t const guid = _slots[index].Guid.load(std::memory_order_relaxed);
        if (!guid)
            return;

        std::atomic<std::uint16_t>* link = &_heads[Bucket(guid)];
        while (link->load(std::memory_order_relaxed) != index)
            link = &_slots[link->load(std::memory_order_relaxed)].Next;

        link->store(_slots[index].Next.load(std::memory_order_relaxed), std::memory_order_release);
        _slots[index].Guid.store(0, std::memory_order_relaxed);
        _slots[index].Next.store(NoSlot, std::memory_order_relaxed);
    }

    std::atomic<std::uint32_t> _running{0};
    std::array<std::atomic<std::uint16_t>, BucketCount> _heads{};
    std::array<Slot, SlotCount> _slots{};
    std::array<Fight, MaxFights> _fights{};
};

#endif
