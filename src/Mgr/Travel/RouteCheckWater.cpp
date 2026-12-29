/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "RouteCheckWater.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "Chat.h"
#include "DBCStores.h"
#include "GameTime.h"
#include "GridDefines.h"
#include "GridTerrainData.h"
#include "Log.h"
#include "Map.h"
#include "MapMgr.h"
#include "ModelIgnoreFlags.h"
#include "Object.h"
#include "PlayerbotOperation.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "RouteCheckWaterRules.h"
#include "Timer.h"
#include "WaterBoxes.h"

namespace
{
using Clock = std::chrono::steady_clock;
namespace Rules = RouteCheckWaterRules;
namespace Boxes = Acore::WaterBoxes;

constexpr std::chrono::milliseconds SLICE{20};  // world-thread time per slice
constexpr float GRID_MARGIN = 10.0f;            // yards around what is asked whose grids are created too
constexpr std::uint32_t OUTSIDE_TRIES = 50;     // draws per outside point before it is given up

enum class Phase : std::uint8_t
{
    Load,
    Inside,
    Outside,
    Lines
};

struct Tile
{
    std::shared_ptr<Boxes::Water const> water;
    Map* map{nullptr};
    std::vector<Rules::CellBox> cells;  // by box number
    std::vector<std::uint64_t> sums;
    float side{0.0f};  // a cell's, in yards
    float height{0.0f};
    std::int32_t low{0};  // the boxes' lowest and, not in it, highest level
    std::int32_t high{0};
};

struct Job
{
    bool running{false};
    std::string folder;
    std::vector<std::string> tiles;
    std::uint32_t seed{1};
    std::size_t next{0};  // the tile
    Phase phase{Phase::Load};
    std::uint32_t done{0};  // points or lines of the phase
    std::uint32_t tries{0};
    Tile tile;
    Rules::Counts counts;  // the tile's
    Rules::Counts total;
    std::mt19937 rng;
    std::vector<std::string> rows;
    std::vector<std::string> summaries;
    std::uint32_t failed{0};  // tiles that could not be asked
    std::uint32_t slices{0};
    Clock::time_point started;
    Clock::duration busy{};
};

Job job;  // touched on the world thread only (the console's call, the queued call and the slices)

void EnsureGrids(Map* map, float minX, float maxX, float minY, float maxY)
{
    GridCoord const low = Acore::ComputeGridCoord(maxX, maxY);  // grid indices fall as x and y grow
    GridCoord const high = Acore::ComputeGridCoord(minX, minY);
    for (std::uint32_t gx = low.x_coord; gx <= high.x_coord; ++gx)
        for (std::uint32_t gy = low.y_coord; gy <= high.y_coord; ++gy)
            map->GetGridTerrainData(GridCoord(gx, gy));
}

// The map's base map, an instance map's too: its grids load the terrain and the collision of the map
Map* AnyMap(std::uint32_t mapId) { return sMapStore.LookupEntry(mapId) ? sMapMgr->CreateBaseMap(mapId) : nullptr; }

bool Sight(Map* map, Rules::Offset const& a, Rules::Offset const& b, Rules::Offset const& shift)
{
    return map->isInLineOfSight(a[0] + shift[0], a[1] + shift[1], a[2] + shift[2], b[0] + shift[0], b[1] + shift[1],
                                b[2] + shift[2], PHASEMASK_NORMAL, LINEOFSIGHT_CHECK_VMAP,
                                VMAP::ModelIgnoreFlags::Nothing);
}

float Length(Rules::Offset const& a, Rules::Offset const& b)
{
    float const dx = b[0] - a[0];
    float const dy = b[1] - a[1];
    float const dz = b[2] - a[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

float Depth(Map* map, Rules::Offset const& a, Rules::Offset const& b)
{
    int const steps = std::max(1, static_cast<int>(std::ceil(Length(a, b) / Rules::GROUND_STEP)));
    std::vector<Rules::GroundSample> samples;
    samples.reserve(steps + 1);
    for (int i = 0; i <= steps; ++i)
    {
        float const t = static_cast<float>(i) / steps;
        float const x = a[0] + (b[0] - a[0]) * t;
        float const y = a[1] + (b[1] - a[1]) * t;
        GridTerrainData* const terrain = map->GetGridTerrainData(x, y);
        float const ground = terrain ? terrain->getHeight(x, y) : INVALID_HEIGHT;
        samples.push_back({ground <= INVALID_HEIGHT, a[2] + (b[2] - a[2]) * t - ground});
    }
    return Rules::GroundDepth(samples);
}

Rules::Offset Centre(Tile const& tile, Rules::Cell const& cell)
{
    return {(cell[0] + 0.5f) * tile.side, (cell[1] + 0.5f) * tile.side, (cell[2] + 0.5f) * tile.height};
}

std::uint32_t BoxAt(Tile const& tile, Rules::Offset const& at) { return tile.water->BoxAt({at[0], at[1], at[2]}); }

Rules::Answer Ask(Tile const& tile, Rules::Offset const& at)
{
    PositionFullTerrainStatus status;
    tile.map->GetFullTerrainStatusForPosition(PHASEMASK_NORMAL, at[0], at[1], at[2], DEFAULT_COLLISION_HEIGHT, status);
    LiquidData const liquid =
        tile.map->GetLiquidData(PHASEMASK_NORMAL, at[0], at[1], at[2], DEFAULT_COLLISION_HEIGHT, {});
    Rules::Answer answer;
    answer.flags = status.liquidInfo.Flags;
    answer.level = status.liquidInfo.Level;
    answer.floorZ = status.floorZ;
    answer.liquidStatus = liquid.Status;
    answer.liquidFlags = liquid.Flags;
    answer.liquidLevel = liquid.Level;
    return answer;
}

// One point of the tile, inside a box or outside every box; false when the draw gave none
bool CheckPoint(bool inside)
{
    Tile const& tile = job.tile;
    std::size_t box = Rules::PickBox(job.rng, tile.sums);
    Rules::Cell cell = Rules::PickCell(job.rng, tile.cells[box]);
    if (!inside)
        cell[2] = Rules::Between(job.rng, tile.low - Rules::OUTSIDE_PAD, tile.high + Rules::OUTSIDE_PAD);
    Rules::Offset const at = Centre(tile, cell);
    if (!inside && BoxAt(tile, at) != Boxes::NONE)
        return false;
    Rules::Answer const answer = Ask(tile, at);
    bool const wet = Rules::Wet(answer.flags, answer.level, at[2]);
    bool const liquidWet =
        answer.liquidStatus != LIQUID_MAP_NO_WATER && Rules::Wet(answer.liquidFlags, answer.liquidLevel, at[2]);
    if (inside)
    {
        ++job.counts.inside;
        job.counts.liquidInsideDry += !liquidWet;
        job.counts.insideDry += !wet;
    }
    else
    {
        ++job.counts.outside;
        job.counts.liquidOutsideWet += liquidWet;
        job.counts.outsideWet += wet;
    }
    if (wet != inside)
        job.rows.push_back(
            Rules::PointRow(job.tiles[job.next], inside, at, inside ? static_cast<std::int64_t>(box) : -1, answer));
    return true;
}

// One draw of a line between two cell centres that the boxes call open; false when they do not
bool CheckLine()
{
    Tile const& tile = job.tile;
    std::size_t const box = Rules::PickBox(job.rng, tile.sums);
    Rules::Cell const first = Rules::PickCell(job.rng, tile.cells[box]);
    Rules::Cell second = first;
    for (int k = 0; k < 3; ++k)
    {
        int const reach = k < 2 ? Rules::LINE_REACH_CELLS : Rules::LINE_REACH_LEVELS;
        second[k] += Rules::Between(job.rng, -reach, reach + 1);
    }
    Rules::Offset const a = Centre(tile, first);
    Rules::Offset const b = Centre(tile, second);
    if (first == second || BoxAt(tile, b) == Boxes::NONE ||
        !tile.water->IsClear({a[0], a[1], a[2]}, {b[0], b[1], b[2]}))
        return false;
    ++job.counts.lines;
    bool wall = false;
    if (!Sight(tile.map, a, b, {0.0f, 0.0f, 0.0f}))
    {
        auto const shifts = Rules::Shifts(tile.side, tile.height);
        wall = std::none_of(shifts.begin(), shifts.end(),
                            [&](Rules::Offset const& shift) { return Sight(tile.map, a, b, shift); });
        ++(wall ? job.counts.wall : job.counts.grazed);
    }
    float const depth = Depth(tile.map, a, b);
    bool const ground = depth > Rules::GROUND_DEPTH;
    job.counts.ground += ground;
    if (wall)
        job.rows.push_back(Rules::LineRow(job.tiles[job.next], a, b, Length(a, b), true, depth));
    if (ground)
        job.rows.push_back(Rules::LineRow(job.tiles[job.next], a, b, Length(a, b), false, depth));
    return true;
}

// The tile's boxes, its map and grids; the reason when it cannot be asked
std::string LoadTile()
{
    std::string const& name = job.tiles[job.next];
    std::filesystem::path const path = std::filesystem::path(job.folder) / (name + ".mwater");
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return "no file " + path.string();
    std::vector<std::uint8_t> const bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::string refusal;
    std::optional<Boxes::TileFile> const file = Boxes::Read(bytes, refusal);
    if (!file)
        return "refused: " + refusal;
    std::vector<std::string> refusals;
    Tile tile;
    tile.water = Boxes::Water::Make({*file}, refusals);
    if (!tile.water || tile.water->GetBoxes().empty())
        return "no boxes";
    tile.map = AnyMap(file->Map);
    if (!tile.map)
        return "no map " + std::to_string(file->Map);
    tile.side = static_cast<float>(1600.0 / 3.0 / file->Cells);
    tile.height = file->Height;
    tile.low = tile.water->GetBoxes().front().Min[2];
    tile.high = tile.water->GetBoxes().front().Max[2];
    std::int32_t minX = tile.water->GetBoxes().front().Min[0];
    std::int32_t maxX = tile.water->GetBoxes().front().Max[0];
    std::int32_t minY = tile.water->GetBoxes().front().Min[1];
    std::int32_t maxY = tile.water->GetBoxes().front().Max[1];
    for (Boxes::Box const& box : tile.water->GetBoxes())
    {
        tile.cells.push_back({box.Min, box.Max});
        tile.low = std::min(tile.low, box.Min[2]);
        tile.high = std::max(tile.high, box.Max[2]);
        minX = std::min(minX, box.Min[0]);
        maxX = std::max(maxX, box.Max[0]);
        minY = std::min(minY, box.Min[1]);
        maxY = std::max(maxY, box.Max[1]);
    }
    tile.sums = Rules::Volumes(tile.cells);
    EnsureGrids(tile.map, minX * tile.side - GRID_MARGIN, maxX * tile.side + GRID_MARGIN,
                minY * tile.side - GRID_MARGIN, maxY * tile.side + GRID_MARGIN);
    job.tile = std::move(tile);
    return std::string();
}

std::string Stamp() { return Acore::Time::TimeToTimestampStr(GameTime::GetGameTime(), "%Y%m%d-%H%M%S"); }

void Finish()
{
    std::string const stamp = Stamp();
    std::filesystem::path const file =
        std::filesystem::path(sLog->GetLogsDir()) / ("route-check-water-" + stamp + ".tsv");
    std::string const summary =
        Rules::SummaryLine("ROUTE check water: " + std::to_string(job.tiles.size() - job.failed) + " tiles", job.total);
    std::ofstream out(file, std::ios::binary);
    if (out)
    {
        out << "# route check water (water movement WM5), " << stamp << ", boxes from " << job.folder << ", seed "
            << job.seed << "; rows are disagreements: tile in|out x y z box flags level floorZ liquid_status "
            << "liquid_flags liquid_level; tile line ax ay az bx by bz yards wall|ground depth\n";
        for (std::string const& row : job.rows)
            out << row << "\n";
        for (std::string const& line : job.summaries)
            out << "# " << line << "\n";
        out << "# " << summary << "\n# failed tiles: " << job.failed << "\n# complete\n";
    }
    LOG_INFO("playerbots", "{}", summary);
    LOG_INFO("playerbots",
             "ROUTE check water: done: {} failed tiles, {:.1f} s elapsed, {:.1f} s on the world thread in {} slices; "
             "report {}",
             job.failed, std::chrono::duration<double>(Clock::now() - job.started).count(),
             std::chrono::duration<double>(job.busy).count(), job.slices,
             out ? file.string() : "not written: " + file.string());
    job = Job();
}

void NextTile()
{
    std::string const& name = job.tiles[job.next];
    job.summaries.push_back(Rules::SummaryLine("tile " + name, job.counts));
    job.total.Add(job.counts);
    job.counts = Rules::Counts();
    job.tile = Tile();
    job.phase = Phase::Load;
    ++job.next;
}

// One point, line draw or tile's load
void Step()
{
    switch (job.phase)
    {
        case Phase::Load:
        {
            // the draws of a tile depend on the seed and the tile's name alone
            std::seed_seq seeds{job.seed, static_cast<std::uint32_t>(std::stoul(job.tiles[job.next]))};
            job.rng.seed(seeds);
            job.done = job.tries = 0;
            std::string const fault = LoadTile();
            if (fault.empty())
                job.phase = Phase::Inside;
            else
            {
                LOG_ERROR("playerbots", "ROUTE check water: tile {}: {}", job.tiles[job.next], fault);
                job.summaries.push_back("tile " + job.tiles[job.next] + ": not asked, " + fault);
                ++job.failed;
                ++job.next;
            }
            break;
        }
        case Phase::Inside:
        case Phase::Outside:
        {
            bool const inside = job.phase == Phase::Inside;
            job.done += CheckPoint(inside);
            if (job.done >= Rules::POINTS || ++job.tries >= Rules::POINTS * OUTSIDE_TRIES)
            {
                job.phase = inside ? Phase::Outside : Phase::Lines;
                job.done = job.tries = 0;
            }
            break;
        }
        case Phase::Lines:
            job.done += CheckLine();
            if (job.done >= Rules::LINES || ++job.tries >= Rules::LINES * Rules::LINE_TRIES)
                NextTile();
            break;
    }
}

bool QueueSlice();

class SliceOperation final : public PlayerbotOperation
{
public:
    bool Execute() override
    {
        if (!job.running)
            return true;
        Clock::time_point const start = Clock::now();
        while (job.next < job.tiles.size() && Clock::now() - start < SLICE)
            Step();
        job.busy += Clock::now() - start;
        ++job.slices;
        if (job.next >= job.tiles.size())
            Finish();
        else if (!QueueSlice())
        {
            LOG_ERROR("playerbots", "ROUTE check water: the world thread's queue is full; stopped at tile {}",
                      job.tiles[job.next]);
            job = Job();
        }
        return true;
    }

    std::string GetName() const override { return "route check water"; }
};

bool QueueSlice()
{
    return PlayerbotWorldThreadProcessor::instance().QueueOperation(std::make_unique<SliceOperation>());
}

// The sight along every line of the file and at a swimmer's radius around it, at once
std::string Lines(std::string const& path)
{
    std::ifstream in{std::filesystem::path(path)};
    if (!in)
        return "ROUTE check water: cannot read " + path;
    std::string const stamp = Stamp();
    std::filesystem::path const file =
        std::filesystem::path(sLog->GetLogsDir()) / ("route-check-water-lines-" + stamp + ".tsv");
    std::ofstream out(file, std::ios::binary);
    if (!out)
        return "ROUTE check water: cannot write " + file.string();
    out << "# route check water line, " << stamp << ", lines from " << path << "; 1 clear, 0 blocked, at radius "
        << DEFAULT_WORLD_OBJECT_SIZE << " yd\n# map x1 y1 z1 x2 y2 z2 yards line left right up down\n";
    std::uint32_t asked = 0;
    std::uint32_t clear = 0;
    std::string text;
    while (std::getline(in, text))
    {
        Rules::Leg leg;
        if (!Rules::ParseLeg(text, leg))
            continue;
        Map* const map = AnyMap(leg.mapId);
        if (!map)
            continue;
        EnsureGrids(map, std::min(leg.from[0], leg.to[0]) - GRID_MARGIN, std::max(leg.from[0], leg.to[0]) + GRID_MARGIN,
                    std::min(leg.from[1], leg.to[1]) - GRID_MARGIN, std::max(leg.from[1], leg.to[1]) + GRID_MARGIN);
        bool all = Sight(map, leg.from, leg.to, {0.0f, 0.0f, 0.0f});
        out << leg.mapId;
        for (Rules::Offset const* end : {&leg.from, &leg.to})
            for (float const value : *end)
                out << "\t" << Rules::Yards(value);
        out << "\t" << Rules::Yards(Length(leg.from, leg.to)) << "\t" << all;
        for (Rules::Offset const& shift : Rules::BodyOffsets(leg.from, leg.to, DEFAULT_WORLD_OBJECT_SIZE))
        {
            bool const sight = Sight(map, leg.from, leg.to, shift);
            all = all && sight;
            out << "\t" << sight;
        }
        out << "\n";
        ++asked;
        clear += all;
    }
    out << "# complete\n";
    return Acore::StringFormat("ROUTE check water: {} lines, {} clear with the body; report {}", asked, clear,
                               file.string());
}

// One line for the caller
std::string Call(std::string const& args)
{
    Rules::Request const request = Rules::ParseRequest(args);
    switch (request.kind)
    {
        case Rules::Kind::Status:
            if (!job.running)
                return "ROUTE check water: none running";
            return Acore::StringFormat("ROUTE check water: tile {}/{} ({}), phase {}, {} done", job.next + 1,
                                       job.tiles.size(), job.tiles[job.next], static_cast<int>(job.phase), job.done);
        case Rules::Kind::Stop:
            if (!job.running)
                return "ROUTE check water: none running";
            job = Job();
            return "ROUTE check water: stopped, no report";
        case Rules::Kind::Line:
            return job.running ? "ROUTE check water: a check is running" : Lines(request.path);
        case Rules::Kind::Run:
            break;
        default:
            return "ROUTE check water: usage: playerbots route check water <folder> <MMMXXYY>... [seed=N] | line "
                   "<file> "
                   "| status | stop";
    }
    if (job.running)
        return "ROUTE check water: a check is running";
    job = Job();
    job.running = true;
    job.folder = request.path;
    job.tiles = request.tiles;
    job.seed = request.seed;
    job.started = Clock::now();
    if (!QueueSlice())
    {
        job = Job();
        return "ROUTE check water: the world thread's queue is full";
    }
    return Acore::StringFormat("ROUTE check water: started, {} tiles from {}; the result goes to the server log",
                               request.tiles.size(), request.path);
}

class CallOperation final : public PlayerbotOperation
{
public:
    explicit CallOperation(std::string args) : _args(std::move(args)) {}

    bool Execute() override
    {
        LOG_INFO("playerbots", "{}", Call(_args));
        return true;
    }

    std::string GetName() const override { return "route check water call"; }

private:
    std::string _args;
};
}  // namespace

bool RouteCheckWater::HandleWaterCommand(ChatHandler* handler, char const* args)
{
    std::string const text = args ? args : "";

    // a session's command runs on its map's thread: the call goes to the world thread
    if (handler->GetSession())
    {
        if (!PlayerbotWorldThreadProcessor::instance().QueueOperation(std::make_unique<CallOperation>(text)))
        {
            handler->SendErrorMessage("ROUTE check water: the world thread's queue is full");
            return false;
        }
        handler->PSendSysMessage("ROUTE check water: queued; the answer goes to the server log");
        return true;
    }

    handler->PSendSysMessage("{}", Call(text));
    return true;
}
