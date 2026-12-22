/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SIGHTINGBOARD_H
#define PLAYERBOTS_SIGHTINGBOARD_H

#include <unordered_map>
#include <vector>

#include "SideTypes.h"

// What a side knows of its enemies: what its members have seen, told after a human delay, forgotten when it is old.
// Only sight writes here. Members write their own slots, each on its map's thread; joining, leaving and reading for the
// side belong to the pass, which runs while no map does.
namespace BgSide
{
constexpr uint32_t SIGHTING_AGE_MS = 25000;
constexpr uint32_t TELL_DELAY_LEAST_MS = 2000;
constexpr uint32_t TELL_DELAY_SPREAD_MS = 2000;
constexpr float MOVED_ON = 40.0f;  // an enemy this far from the point told is news again

struct SeenEnemy
{
    uint64_t Enemy = 0;
    Point At;
    bool Healer = false;
};

inline uint32_t TellDelay(MemberId member)
{
    constexpr uint32_t mixer = 2654435761u;
    constexpr uint32_t highBits = 16;
    return TELL_DELAY_LEAST_MS + ((member * mixer) >> highBits) % (TELL_DELAY_SPREAD_MS + 1);
}

class SightingBoard
{
public:
    void Join(MemberId member, uint32_t delayMs) { _slots[member].DelayMs = delayMs; }
    void Leave(MemberId member) { _slots.erase(member); }

    // Everything the member sees now
    void See(MemberId member, std::vector<SeenEnemy> const& seen, uint32_t nowMs)
    {
        auto const slot = _slots.find(member);
        if (slot == _slots.end())
            return;

        std::unordered_map<uint64_t, Report>& reports = slot->second.Reports;
        std::erase_if(reports, [&](auto const& entry) { return Old(entry.second, nowMs); });
        for (SeenEnemy const& enemy : seen)
        {
            auto const [it, isNew] = reports.try_emplace(enemy.Enemy);
            Report& report = it->second;
            if (isNew)
                report.FirstMs = report.SinceMs = nowMs;
            else if (report.Pending && nowMs - report.SinceMs >= slot->second.DelayMs)
            {
                report.ToldAt = report.At;
                report.HasTold = true;
                report.Pending = false;
            }
            if (!report.Pending && Straight(report.ToldAt, enemy.At) > MOVED_ON)
            {
                report.Pending = true;
                report.SinceMs = nowMs;
            }
            report.At = enemy.At;
            report.Healer = enemy.Healer;
            report.LastMs = nowMs;
        }
    }

    // The member saw this enemy die
    void Fell(MemberId member, uint64_t enemy)
    {
        if (auto const slot = _slots.find(member); slot != _slots.end())
            slot->second.Reports.erase(enemy);
    }

    // What the side knows now, for the questions of one pass; with `viewer` what that member knows, its own sight at
    // once
    std::function<Crowd(Point const&)> Known(uint32_t nowMs, float radius = AT_PLACE, MemberId viewer = NO_MEMBER) const
    {
        return [known = Merge(nowMs, viewer), radius](Point const& point)
        {
            Crowd crowd;
            for (auto const& [enemy, report] : known)
            {
                if (Straight(report.At, point) > radius)
                    continue;
                crowd.FirstMs = crowd.Number ? std::min(crowd.FirstMs, report.FirstMs) : report.FirstMs;
                crowd.LastMs = std::max(crowd.LastMs, report.LastMs);
                ++crowd.Number;
                crowd.Healers += report.Healer;
            }
            return crowd;
        };
    }

private:
    struct Report
    {
        Point At;
        Point ToldAt;  // what the side believes while the newer point is on its way
        bool HasTold = false;
        bool Pending = true;
        bool Healer = false;
        uint32_t FirstMs = 0;
        uint32_t SinceMs = 0;  // since when a telling is on its way
        uint32_t LastMs = 0;
    };

    struct Slot
    {
        uint32_t DelayMs = 0;
        std::unordered_map<uint64_t, Report> Reports;
    };

    static bool Old(Report const& report, uint32_t nowMs) { return nowMs - report.LastMs > SIGHTING_AGE_MS; }

    // Each enemy once, by its latest sight
    std::unordered_map<uint64_t, Report> Merge(uint32_t nowMs, MemberId viewer) const
    {
        std::unordered_map<uint64_t, Report> known;
        for (auto const& [member, slot] : _slots)
            for (auto const& [enemy, report] : slot.Reports)
            {
                bool const current = member == viewer || (report.Pending && nowMs - report.SinceMs >= slot.DelayMs);
                if (Old(report, nowMs) || (!current && !report.HasTold))
                    continue;

                Report told = report;
                if (!current)
                    told.At = report.ToldAt;
                auto const [it, isNew] = known.try_emplace(enemy, told);
                if (isNew)
                    continue;
                told.FirstMs = it->second.FirstMs = std::min(it->second.FirstMs, told.FirstMs);
                if (told.LastMs > it->second.LastMs)
                    it->second = told;
            }
        return known;
    }

    std::unordered_map<MemberId, Slot> _slots;
};
}  // namespace BgSide

#endif
