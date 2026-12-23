/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PLACEMEMORYTEXT_H
#define _PLAYERBOT_PLACEMEMORYTEXT_H

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

#include "PlaceMemoryRules.h"

// A bot's memory of places as its row keeps it (economy EC36b, playerbots_bot_places): entries end with ';', their
// fields are divided by ':'. A number is written so that it reads back as the same number. Std only.
namespace GatherPlaces::Text
{
namespace Detail
{
template <typename Number>
void Put(std::string& text, Number value, char after)
{
    char digits[32];
    auto const end = std::to_chars(digits, digits + sizeof(digits), value);
    text.append(digits, end.ptr);
    text += after;
}

// The fields of one entry in order; a missing or bad one marks the entry
struct Reader
{
    std::string_view left;
    bool ok{true};

    template <typename Number>
    Number Take()
    {
        std::size_t const end = left.find(':');
        std::string_view const field = left.substr(0, end);
        left = end == std::string_view::npos ? std::string_view{} : left.substr(end + 1);
        Number value{};
        auto const read = std::from_chars(field.data(), field.data() + field.size(), value);
        ok = ok && !field.empty() && read.ec == std::errc{} && read.ptr == field.data() + field.size();
        return value;
    }

    double Sum()
    {
        double const value = Take<double>();
        ok = ok && std::isfinite(value) && value >= 0.0;
        return value;
    }

    Key TakeKey()
    {
        Key key;
        key.zone = Take<std::uint32_t>();
        std::uint32_t const way = Take<std::uint32_t>();
        key.way = way < GatherRate::WAYS ? static_cast<GatherRate::Way>(way) : GatherRate::Way::None;
        key.entry = Take<std::uint32_t>();
        ok = ok && Valid(key);
        return key;
    }
};

inline void PutKey(std::string& text, Key const& key)
{
    Put(text, key.zone, ':');
    Put(text, static_cast<std::uint32_t>(key.way), ':');
    Put(text, key.entry, ':');
}

template <typename Read>
void ForEach(std::string_view text, Read&& read)
{
    while (!text.empty())
    {
        std::size_t const end = text.find(';');
        Reader reader{text.substr(0, end)};
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
        read(reader);
    }
}
}  // namespace Detail

inline std::string OfPlaces(Memory const& memory)
{
    std::string text;
    for (Place const& place : memory.places)
    {
        Detail::PutKey(text, place.key);
        for (double const sum : {place.minutes, place.coins, place.copper, place.units, place.settled})
            Detail::Put(text, sum, ':');
        Detail::Put(text, place.foundAt, ':');
        Detail::Put(text, place.lastAt, ';');
    }
    return text;
}

inline std::string OfWaiting(Memory const& memory)
{
    std::string text;
    for (Waiting const& entry : memory.waiting)
    {
        Detail::PutKey(text, entry.key);
        Detail::Put(text, entry.item, ':');
        Detail::Put(text, entry.units, ':');
        Detail::Put(text, entry.weight, ':');
        Detail::Put(text, entry.at, ';');
    }
    return text;
}

// The memory of a row. An entry that does not read, a place told twice, one past the bounds and units of a place that
// is not held are left out
inline Memory Read(std::string_view places, std::string_view waiting)
{
    Memory memory;
    Detail::ForEach(
        places,
        [&memory](Detail::Reader& reader)
        {
            Place place;
            place.key = reader.TakeKey();
            for (double* sum : {&place.minutes, &place.coins, &place.copper, &place.units, &place.settled})
                *sum = reader.Sum();
            place.foundAt = reader.Take<std::uint32_t>();
            place.lastAt = reader.Take<std::uint32_t>();
            if (reader.ok && reader.left.empty() && memory.places.size() < PLACES && !Find(memory, place.key))
                memory.places.push_back(place);
        });
    Detail::ForEach(waiting,
                    [&memory](Detail::Reader& reader)
                    {
                        Waiting entry;
                        entry.key = reader.TakeKey();
                        entry.item = reader.Take<std::uint32_t>();
                        entry.units = reader.Take<std::uint32_t>();
                        entry.weight = reader.Sum();
                        entry.at = reader.Take<std::uint32_t>();
                        if (reader.ok && reader.left.empty() && entry.item && entry.units &&
                            memory.waiting.size() < WAITING && Find(memory, entry.key))
                            memory.waiting.push_back(entry);
                    });
    std::stable_sort(memory.waiting.begin(), memory.waiting.end(),
                     [](Waiting const& a, Waiting const& b) { return a.at < b.at; });
    return memory;
}
}  // namespace GatherPlaces::Text

#endif
