/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TRAVELPOINTFILE_H
#define _PLAYERBOT_TRAVELPOINTFILE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ios>
#include <string>
#include <system_error>
#include <vector>

// The travel graph's path points as a file beside the server. Twelve million rows take a database half a minute to
// hand over and a file a fraction of a second, so the loader (TravelGraph.cpp) writes what it read and the next start
// reads the file. The file carries the stamp of the table it was read from; it is used only while the table's stamp is
// the same. The rows come back exactly as they went in, so a load from the file is a load from the table.
// Standalone (tests/travel-point-file-selftest.cpp); one build writes and reads it, so it has the machine's byte order.
namespace TravelPointFile
{
struct Row
{
    std::uint32_t fromId{0};
    std::uint32_t toId{0};
    std::uint32_t nr{0};
    std::uint32_t mapId{0};
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
};

// Rows of one link on one map with consecutive numbers; their coordinates lie in the file in row order
struct Run
{
    std::uint32_t fromId{0};
    std::uint32_t toId{0};
    std::uint32_t firstNr{0};
    std::uint32_t mapId{0};
    std::uint32_t count{0};
};

struct Point
{
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
};

// The file: this head, the points, the runs, the stamp's bytes
struct Head
{
    std::array<char, 8> magic{};
    std::uint32_t version{0};
    std::uint32_t stampBytes{0};
    std::uint64_t points{0};
    std::uint64_t runs{0};
    std::uint64_t sum{0};  // of the points and the runs
};

static_assert(sizeof(Run) == 20 && sizeof(Point) == 12 && sizeof(Head) == 40);

inline constexpr std::array<char, 8> MAGIC{'T', 'R', 'V', 'P', 'O', 'I', 'N', 'T'};
inline constexpr std::uint32_t VERSION = 1;
inline constexpr std::size_t BLOCK_POINTS = 65536;

// A running sum over whole 32-bit words that a changed, missing or moved word changes
class Sum
{
public:
    void Add(void const* data, std::size_t bytes)
    {
        char const* from = static_cast<char const*>(data);
        for (std::size_t at = 0; at + sizeof(std::uint32_t) <= bytes; at += sizeof(std::uint32_t))
        {
            std::uint32_t word = 0;
            std::memcpy(&word, from + at, sizeof(word));
            _value = (_value ^ word) * 1099511628211ULL;
        }
    }

    std::uint64_t Value() const { return _value; }

private:
    std::uint64_t _value{14695981039346656037ULL};
};

// Writes under a name of its own and takes the file's name only when it is whole: an interrupted write leaves the old
// file, or none
class Writer
{
public:
    explicit Writer(std::filesystem::path const& path) : _path(path), _part(path)
    {
        _part += ".part";
        _file.open(_part, std::ios::binary | std::ios::trunc);
        Head const empty;
        _file.write(reinterpret_cast<char const*>(&empty), sizeof(empty));
        _block.reserve(BLOCK_POINTS);
    }

    ~Writer()
    {
        if (_done)
            return;
        _file.close();
        std::error_code ignored;
        std::filesystem::remove(_part, ignored);
    }

    Writer(Writer const&) = delete;
    Writer& operator=(Writer const&) = delete;

    void Add(Row const& row)
    {
        if (_runs.empty() || _runs.back().fromId != row.fromId || _runs.back().toId != row.toId ||
            _runs.back().mapId != row.mapId || _runs.back().firstNr + _runs.back().count != row.nr)
            _runs.push_back({row.fromId, row.toId, row.nr, row.mapId, 0});
        ++_runs.back().count;
        _block.push_back({row.x, row.y, row.z});
        if (_block.size() == BLOCK_POINTS)
            FlushBlock();
    }

    // False when the disk refused something; the file then stays as it was
    bool Finish(std::string const& stamp)
    {
        FlushBlock();
        std::size_t const runBytes = _runs.size() * sizeof(Run);
        _file.write(reinterpret_cast<char const*>(_runs.data()), static_cast<std::streamsize>(runBytes));
        _sum.Add(_runs.data(), runBytes);
        _file.write(stamp.data(), static_cast<std::streamsize>(stamp.size()));
        Head const head{MAGIC, VERSION, static_cast<std::uint32_t>(stamp.size()), _points, _runs.size(), _sum.Value()};
        _file.seekp(0);
        _file.write(reinterpret_cast<char const*>(&head), sizeof(head));
        _file.close();
        if (!_file)
            return false;
        std::error_code error;
        std::filesystem::rename(_part, _path, error);
        _done = !error;
        return _done;
    }

private:
    void FlushBlock()
    {
        std::size_t const bytes = _block.size() * sizeof(Point);
        _file.write(reinterpret_cast<char const*>(_block.data()), static_cast<std::streamsize>(bytes));
        _sum.Add(_block.data(), bytes);
        _points += _block.size();
        _block.clear();
    }

    std::filesystem::path _path;
    std::filesystem::path _part;
    std::ofstream _file;
    std::vector<Point> _block;
    std::vector<Run> _runs;
    std::uint64_t _points{0};
    Sum _sum;
    bool _done{false};
};

// A whole file with this stamp, read into memory: the rows are handed out only after everything about it was checked
class Reader
{
public:
    // False when there is no file, or it is another table's or damaged
    bool Open(std::filesystem::path const& path, std::string const& stamp)
    {
        std::ifstream file(path, std::ios::binary);
        Head head;
        if (stamp.empty() || !file || !file.read(reinterpret_cast<char*>(&head), sizeof(head)))
            return false;
        std::error_code error;
        std::uint64_t const size = std::filesystem::file_size(path, error);
        if (error || head.magic != MAGIC || head.version != VERSION || head.stampBytes != stamp.size() ||
            head.points > size / sizeof(Point) || head.runs > size / sizeof(Run) ||
            size != sizeof(Head) + head.points * sizeof(Point) + head.runs * sizeof(Run) + head.stampBytes)
            return false;

        // The stamp first: another table's file costs no read of its points
        std::string written(head.stampBytes, '\0');
        file.seekg(static_cast<std::streamoff>(size - head.stampBytes));
        if (!file.read(written.data(), static_cast<std::streamsize>(written.size())) || written != stamp)
            return false;

        _points.resize(head.points);
        _runs.resize(head.runs);
        file.seekg(sizeof(Head));
        std::size_t const pointBytes = _points.size() * sizeof(Point);
        std::size_t const runBytes = _runs.size() * sizeof(Run);
        file.read(reinterpret_cast<char*>(_points.data()), static_cast<std::streamsize>(pointBytes));
        file.read(reinterpret_cast<char*>(_runs.data()), static_cast<std::streamsize>(runBytes));
        if (!file)
            return false;

        Sum sum;
        sum.Add(_points.data(), pointBytes);
        sum.Add(_runs.data(), runBytes);
        std::uint64_t listed = 0;
        for (Run const& run : _runs)
            listed += run.count;
        return sum.Value() == head.sum && listed == head.points;
    }

    std::size_t Points() const { return _points.size(); }

    template <typename Take>
    void ForEach(Take&& take) const
    {
        std::size_t at = 0;
        for (Run const& run : _runs)
            for (std::uint32_t index = 0; index < run.count; ++index, ++at)
                take(Row{run.fromId, run.toId, run.firstNr + index, run.mapId, _points[at].x, _points[at].y,
                         _points[at].z});
    }

private:
    std::vector<Point> _points;
    std::vector<Run> _runs;
};
}  // namespace TravelPointFile

#endif
