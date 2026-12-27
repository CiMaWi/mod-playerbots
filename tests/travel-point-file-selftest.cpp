/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the travel graph's point file (src/Mgr/Travel/TravelPointFile.h): the rows that went in come out
// bit for bit and in order, and a file of another table, a damaged, a cut and an unfinished one are refused.
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

#include "TravelPointFile.h"

namespace
{
std::uint32_t passed = 0;
std::uint32_t failed = 0;

void Check(bool ok, char const* what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::cout << "FAIL " << what << "\n";
    }
}

bool SameBits(TravelPointFile::Row const& a, TravelPointFile::Row const& b) { return !std::memcmp(&a, &b, sizeof(a)); }

// Links of many lengths, a link that changes map midway, a gap in the numbers, odd floats, more than one block
std::vector<TravelPointFile::Row> TestRows()
{
    std::vector<TravelPointFile::Row> rows;
    for (std::uint32_t link = 0; link < 700; ++link)
        for (std::uint32_t nr = 0; nr < 1 + (link * 37) % 251; ++nr)
            rows.push_back({link / 5, link, nr, link == 41 && nr > 9 ? 571u : link % 3, link * 1.1f, nr / 3.0f, -0.0f});
    rows.push_back({900, 7, 0, 0, std::numeric_limits<float>::denorm_min(), 1e30f, -1e-30f});
    rows.push_back({900, 7, 2, 0, std::nanf(""), std::numeric_limits<float>::infinity(), 0.1f});
    rows.push_back({4000000000u, 4000000001u, 0, 1, 1.0f, 2.0f, 3.0f});
    return rows;
}

bool Write(std::filesystem::path const& path, std::vector<TravelPointFile::Row> const& rows, std::string const& stamp)
{
    TravelPointFile::Writer writer(path);
    for (TravelPointFile::Row const& row : rows)
        writer.Add(row);
    return writer.Finish(stamp);
}

bool Opens(std::filesystem::path const& path, std::string const& stamp)
{
    TravelPointFile::Reader reader;
    return reader.Open(path, stamp);
}

void Flip(std::filesystem::path const& path, std::uint64_t at)
{
    std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
    file.seekg(static_cast<std::streamoff>(at));
    char const old = static_cast<char>(file.get());
    file.seekp(static_cast<std::streamoff>(at));
    file.put(static_cast<char>(old ^ 1));
}
}  // namespace

int main()
{
    std::filesystem::path const dir = std::filesystem::temp_directory_path() / "travel-point-file-selftest";
    std::filesystem::create_directories(dir);
    std::filesystem::path const path = dir / "points.bin";
    std::string const stamp = "db|2026-12-23 18:29:39|2026-12-23 18:31:27|12064242|289541808|200000000";
    std::vector<TravelPointFile::Row> const rows = TestRows();

    Check(!Opens(path, stamp) || std::filesystem::remove(path), "no file is no answer");
    Check(Write(path, rows, stamp), "the file is written");
    Check(!std::filesystem::exists(dir / "points.bin.part"), "a finished write leaves no part file");

    TravelPointFile::Reader reader;
    Check(reader.Open(path, stamp), "the file opens with its stamp");
    Check(reader.Points() == rows.size() && rows.size() > TravelPointFile::BLOCK_POINTS, "every row is counted");
    std::size_t at = 0;
    bool same = true;
    reader.ForEach(
        [&](TravelPointFile::Row const& row)
        {
            same = same && at < rows.size() && SameBits(row, rows[at]);
            ++at;
        });
    Check(same && at == rows.size(), "the rows come back bit for bit, in order");

    std::string other = stamp;
    other[12] = '7';
    Check(!Opens(path, other), "another table's stamp is refused");
    Check(!Opens(path, stamp + "0"), "a longer stamp is refused");
    Check(!Opens(path, ""), "no stamp opens nothing");

    std::uint64_t const size = std::filesystem::file_size(path);
    for (std::uint64_t const where : {std::uint64_t{0}, std::uint64_t{9}, std::uint64_t{20}, std::uint64_t{45},
                                      size / 2, size - stamp.size() - 3, size - 1})
    {
        Flip(path, where);
        Check(!Opens(path, stamp), "a changed byte is refused");
        Flip(path, where);
    }
    Check(Opens(path, stamp), "the file is whole again");

    {
        TravelPointFile::Writer writer(path);
        writer.Add(rows[0]);
    }
    Check(Opens(path, stamp), "a write that never finished leaves the old file");
    Check(!std::filesystem::exists(dir / "points.bin.part"), "and no part file");

    std::filesystem::resize_file(path, size - 12);
    Check(!Opens(path, stamp), "a cut file is refused");
    Check(Write(path, rows, stamp) && Opens(path, stamp), "a new write replaces it");
    Check(Write(path, {}, stamp) && Opens(path, stamp), "a file without rows opens");

    std::filesystem::remove(path);
    std::filesystem::remove(dir);
    std::cout << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
