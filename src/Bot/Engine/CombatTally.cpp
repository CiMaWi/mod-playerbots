/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "CombatTally.h"

namespace CombatTally
{
void PowerGate::Note(Resource resource, std::uint32_t amount, std::uint32_t nowMs, std::uint16_t row)
{
    auto const index = static_cast<std::size_t>(resource);
    if (index >= GATED_RESOURCES)
        return;

    if (row != NO_ROW && (_rowTick != _tick || amount < _rowAmount))
    {
        _row = row;
        _rowAmount = amount;
        _rowTick = _tick;
    }

    Noted& noted = _noted[index];
    if (noted.tick == _tick && amount >= noted.amount)
        return;

    noted.amount = amount;
    noted.atMs = nowMs;
    noted.tick = _tick;
}

bool PowerGate::Unmet(Resource resource, std::uint32_t nowMs, std::uint32_t points) const
{
    auto const index = static_cast<std::size_t>(resource);
    if (index >= GATED_RESOURCES)
        return false;

    Noted const& noted = _noted[index];
    return noted.amount && nowMs - noted.atMs <= GATE_WINDOW_MS && points < noted.amount;
}

std::uint32_t PowerGate::Recent(std::uint32_t nowMs) const
{
    std::uint32_t recent = 0;
    for (std::size_t i = 0; i < GATED_RESOURCES; ++i)
        if (_noted[i].amount && nowMs - _noted[i].atMs <= GATE_WINDOW_MS)
            recent |= 1u << i;
    return recent;
}

bool PowerGate::NotedThisTick(Resource resource) const
{
    auto const index = static_cast<std::size_t>(resource);
    return index < GATED_RESOURCES && _noted[index].tick == _tick;
}

std::uint32_t PowerGate::Amount(Resource resource) const
{
    auto const index = static_cast<std::size_t>(resource);
    return index < GATED_RESOURCES ? _noted[index].amount : 0;
}

void PowerGate::Refused(Resource resource, std::uint32_t nowMs)
{
    auto const index = static_cast<std::size_t>(resource);
    if (index >= RESOURCE_COUNT)
        return;

    _refusedMs[index] = nowMs;
    _refused |= static_cast<std::uint16_t>(1u << index);
}

bool PowerGate::RefusedWithin(Resource resource, std::uint32_t nowMs, std::uint32_t windowMs) const
{
    auto const index = static_cast<std::size_t>(resource);
    return index < RESOURCE_COUNT && (_refused & (1u << index)) && nowMs - _refusedMs[index] <= windowMs;
}

void Fight::Open(std::uint32_t nowMs, std::uint32_t groupSize, TickReading const& pull, bool ranged)
{
    if (_open)
        return;

    *this = Fight();
    _open = true;
    _ranged = ranged;
    Restart(nowMs, std::max<std::uint32_t>(groupSize, 1), pull);
}

void Fight::Tick(std::uint32_t nowMs, Share share, std::uint32_t enemies, bool cast, TickReading const& reading)
{
    if (!_open)
        return;

    if (!_ticked)
    {
        _ticked = true;
        _lastShare = share;
        _lastAtCap = reading.atCap;
        _lastSwinging = reading.swinging;
    }
    Attribute(nowMs);

    _lastShare = share;
    _lastAtCap = reading.atCap;
    _lastSwinging = reading.swinging;
    _sums.topRank = std::max(_sums.topRank, reading.rank);
    _sums.lowestHealthPct = std::min(_sums.lowestHealthPct, reading.healthPct);
    _sums.maxEnemies = std::max(_sums.maxEnemies, enemies);
    if (cast)
        ++_sums.casts;
}

bool Fight::SplitDue(std::uint32_t nowMs) const { return _open && nowMs - _startMs >= SPLIT_MS; }

std::optional<Summary> Fight::Split(std::uint32_t nowMs, TickReading const& pull)
{
    if (!SplitDue(nowMs))
        return std::nullopt;

    Summary const part = Part(nowMs);
    Restart(nowMs, part.groupSize, pull);
    // the fight's own facts go on into the next part; its acts start again
    _sums.topRank = part.topRank;
    _sums.bigReady = part.bigReady;
    _ticked = false;
    return part;
}

std::optional<Summary> Fight::Close(std::uint32_t nowMs)
{
    if (!_open)
        return std::nullopt;

    Summary const summary = Part(nowMs);
    *this = Fight();
    return summary;
}

Summary Fight::Part(std::uint32_t nowMs)
{
    if (_ticked)
        Attribute(nowMs);
    else
        _sums.shareMs[static_cast<std::size_t>(Share::Idle)] = nowMs - _startMs;
    Summary part = _sums;
    part.lengthMs = nowMs - _startMs;
    part.ticked = _ticked;
    return part;
}

void Fight::Restart(std::uint32_t nowMs, std::uint32_t groupSize, TickReading const& pull)
{
    _sums = Summary();
    _sums.groupSize = groupSize;
    _sums.pullHealthPct = pull.healthPct;
    _sums.pullPowerPct = pull.powerPct;
    _sums.lowestHealthPct = pull.healthPct;
    _startMs = nowMs;
    _lastTickMs = nowMs;
}

void Fight::Attribute(std::uint32_t nowMs)
{
    std::uint32_t const elapsed = nowMs - _lastTickMs;
    _sums.shareMs[static_cast<std::size_t>(_lastShare)] += elapsed;
    if (_lastAtCap)
        _sums.capMs += elapsed;
    if (_lastSwinging && _lastShare == Share::Idle)
        _sums.swingMs += elapsed;
    _lastTickMs = nowMs;
}

void Fight::NoteInterrupt(bool vain)
{
    if (!_open)
        return;
    ++_sums.interrupts;
    if (vain)
        ++_sums.interruptsVain;
}

void Fight::NoteStop(CastKind kind, bool longTool)
{
    if (!_open)
        return;
    ++_sums.stops[static_cast<std::size_t>(kind)];
    if (!longTool)
        return;
    ++_sums.stopsLong;
    if (kind == CastKind::Bolt)
        ++_sums.stopsLongBolt;
}

void Fight::NoteOwnMoveCut()
{
    if (_open)
        ++_sums.ownMoveCuts;
}

void Fight::NoteAreaOnControlled()
{
    if (_open)
        ++_sums.areaOnControlled;
}

void Fight::NoteBigCooldown()
{
    if (_open)
        ++_sums.bigCooldowns;
}

void Fight::NoteHeal(std::uint32_t landed, std::uint32_t over)
{
    if (!_open)
        return;
    _sums.healLanded += landed;
    _sums.healOver += over;
}

void Fight::NoteRank(std::uint32_t rank)
{
    if (_open)
        _sums.topRank = std::max(_sums.topRank, rank);
}

void Fight::NoteBigReady()
{
    if (_open)
        _sums.bigReady = true;
}
}  // namespace CombatTally
