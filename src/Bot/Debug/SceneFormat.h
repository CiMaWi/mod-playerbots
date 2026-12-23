/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_SCENEFORMAT_H
#define _PLAYERBOT_SCENEFORMAT_H

#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

// The scene's recording (awareness-3 AT3a, PLAN §3.6): a watched bot's frame, what a human in its place would see,
// twice a second; the ring that keeps the last five minutes; the file's lines, the contract with the hub's
// tools/awareness/scene.js (.claude/docs/world-log.md). Engine-free, so tests/scene-format-selftest.cpp proves the
// beat, the ring and the lines. Frames hold values only: a word is a view of a literal of a rules' word table (static
// storage), never of a unit's or a bot's memory
namespace SceneFormat
{
constexpr int VERSION = 1;
constexpr std::uint32_t INTERVAL_MS = 500;
constexpr std::size_t RING_FRAMES = 600;  // five minutes at INTERVAL_MS
constexpr std::size_t UNITS_MAX = 32;     // AwarenessRules::PICTURE_SIZE (Scene.cpp asserts it)
constexpr std::size_t ROUTE_POINTS = 3;   // AwarenessRules::PATH_AHEAD_POINTS
constexpr std::size_t WAY_POINTS = 32;    // a longer way keeps its first points; the goal is always its end
constexpr std::size_t DECISIONS_MAX = 5;  // BotWatch keeps five rows per bot
constexpr std::size_t FILE_NAME_MAX = 40;
constexpr float NO_BAND = 1.0e9f;  // AwarenessRules::NO_BAND_YARDS: no height band (a flyer), null in the file
// Thirty minutes at INTERVAL_MS: a player's recording ends there (AT3b)
constexpr std::size_t PLAYER_FRAMES = 3600;

struct Point
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

// The subject: its place with height, heading, pace (the running move's speed, 0 standing), health in percent
struct Self
{
    std::uint64_t guid = 0;
    std::uint8_t level = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float o = 0.0f;
    float speed = 0.0f;
    float hp = 0.0f;
    bool mounted = false;
    bool fight = false;
};

// One unit of the subject's picture (AwarenessRules::Seen, the fields the scene shows)
struct Unit
{
    std::uint64_t guid = 0;
    std::uint32_t entry = 0;
    std::int16_t levelDiff = 0;
    std::string_view rank;
    std::string_view side;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    Point homePoint;     // JSON key "home": the unit's spawn point
    float reach = 0.0f;  // aggro reach against the subject, 0 for none
    float band = NO_BAND;
    bool sight = true;
    bool endSees = true;
    std::string_view motion;
    float wander = 0.0f;  // a wanderer's radius, 0 for every other unit
    std::uint8_t routeCount = 0;
    std::array<float, ROUTE_POINTS> routeX{};
    std::array<float, ROUTE_POINTS> routeY{};
    std::uint64_t fights = 0;
    std::string_view answer;  // the stored judgement on it (the walk's answer), empty: none asked
};

struct Decision
{
    std::string_view kind;
    std::string choice;
    std::string reason;
    float value = 0.0f;
};

struct Frame
{
    std::uint64_t t = 0;  // UTC ms (WorldLog::NowMs)
    Self self;
    std::uint8_t wayCount = 0;
    std::array<Point, WAY_POINTS> way{};
    bool hasGoal = false;
    Point goal;
    // What holds it; an empty word is null
    std::string_view layer;
    std::string_view walkAnswer;
    std::uint64_t walkGuid = 0;
    std::string_view status;
    std::string order;
    std::uint8_t decisionCount = 0;
    std::array<Decision, DECISIONS_MAX> decisions{};
    std::uint8_t unitCount = 0;
    std::array<Unit, UNITS_MAX> units{};

    // A ring's slot taken again: every count and word cleared, the strings keep their capacity
    void Reset()
    {
        t = 0;
        self = Self{};
        wayCount = 0;
        hasGoal = false;
        goal = Point{};
        layer = {};
        walkAnswer = {};
        walkGuid = 0;
        status = {};
        order.clear();
        decisionCount = 0;
        unitCount = 0;
    }
};

// The file's first line
struct Header
{
    std::string session;
    std::string subject = "bot";  // "bot" or "player"
    std::string who;
    std::uint32_t map = 0;
    std::uint32_t instance = 0;
    std::string core;
};

// T1: frames on a fixed beat (next += INTERVAL_MS), so 30 s of 50 to 100 ms server ticks give 60 frames, not the 52 of
// "now + interval"; after a gap of a whole interval or more (a teleport, a map change) the beat starts again at now
struct Clock
{
    std::uint32_t nextMs = 0;
    bool started = false;
};

// Whether a frame is due at nowMs (a wrapping ms clock, getMSTime); moves the beat when it is
inline bool Due(Clock& clock, std::uint32_t nowMs)
{
    if (!clock.started)
    {
        clock.started = true;
        clock.nextMs = nowMs + INTERVAL_MS;
        return true;
    }
    std::int32_t const late = static_cast<std::int32_t>(nowMs - clock.nextMs);
    if (late < 0)
        return false;
    clock.nextMs = static_cast<std::uint32_t>(late) >= INTERVAL_MS ? nowMs + INTERVAL_MS : clock.nextMs + INTERVAL_MS;
    return true;
}

// The last RING_FRAMES frames; its storage is made once (on the world thread) and only overwritten after
class Ring
{
public:
    explicit Ring(std::size_t size = RING_FRAMES) : _frames(size ? size : 1) {}

    // The slot of the next frame, cleared; the oldest frame goes when the ring is full
    Frame& Next()
    {
        Frame& frame = _frames[_next];
        _next = (_next + 1) % _frames.size();
        if (_count < _frames.size())
            ++_count;
        frame.Reset();
        return frame;
    }

    std::size_t Count() const { return _count; }

    // A copy, oldest first
    std::vector<Frame> Ordered() const
    {
        std::vector<Frame> out;
        out.reserve(_count);
        std::size_t const first = (_next + _frames.size() - _count) % _frames.size();
        for (std::size_t i = 0; i < _count; ++i)
            out.push_back(_frames[(first + i) % _frames.size()]);
        return out;
    }

private:
    std::vector<Frame> _frames;
    std::size_t _next = 0;
    std::size_t _count = 0;
};

// A player's recording from start to stop (AT3b): one frame more at each beat, at most its cap. It grows instead of
// taking thirty minutes of storage at the start, and a deque never moves the frames it holds. Full, it takes no frame:
// the world thread then writes it and ends the recording
class Pile
{
public:
    explicit Pile(std::size_t cap = PLAYER_FRAMES) : _cap(cap ? cap : 1) {}

    // The next frame, or null when the pile is full
    Frame* Next()
    {
        if (Full())
            return nullptr;
        return &_frames.emplace_back();
    }

    bool Full() const { return _frames.size() >= _cap; }
    std::size_t Count() const { return _frames.size(); }
    std::deque<Frame> const& Frames() const { return _frames; }

    // The frames moved out (the recording's end), the pile empty again
    std::deque<Frame> Take()
    {
        std::deque<Frame> taken;
        taken.swap(_frames);
        return taken;
    }

private:
    std::size_t _cap;
    std::deque<Frame> _frames;
};

// A JSON string with its quotes
inline void AppendText(std::string& out, std::string_view text)
{
    constexpr char HEX[] = "0123456789abcdef";
    out.push_back('"');
    for (char const c : text)
    {
        unsigned char const u = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\')
        {
            out.push_back('\\');
            out.push_back(c);
        }
        else if (u < 0x20)
        {
            out.append("\\u00");
            out.push_back(HEX[u >> 4]);
            out.push_back(HEX[u & 0xF]);
        }
        else
            out.push_back(c);
    }
    out.push_back('"');
}

// A word, null when empty
inline void AppendWord(std::string& out, std::string_view word)
{
    if (word.empty())
        out.append("null");
    else
        AppendText(out, word);
}

// A 64-bit guid as a decimal string (a JSON number loses its low bits in node)
inline void AppendGuid(std::string& out, std::uint64_t guid)
{
    char buffer[24];
    std::to_chars_result const done = std::to_chars(buffer, buffer + sizeof(buffer), guid);
    out.push_back('"');
    out.append(buffer, done.ptr);
    out.push_back('"');
}

template <class Integer>
inline void AppendInteger(std::string& out, Integer value)
{
    char buffer[24];
    std::to_chars_result const done = std::to_chars(buffer, buffer + sizeof(buffer), value);
    out.append(buffer, done.ptr);
}

// A number with fixed decimals; null for one that is not finite
inline void AppendNumber(std::string& out, float value, int decimals)
{
    if (!std::isfinite(value))
    {
        out.append("null");
        return;
    }
    char buffer[48];
    std::to_chars_result const done =
        std::to_chars(buffer, buffer + sizeof(buffer), static_cast<double>(value), std::chars_format::fixed, decimals);
    if (done.ec != std::errc())
    {
        out.append("null");
        return;
    }
    out.append(buffer, done.ptr);
}

inline void AppendBool(std::string& out, bool value) { out.append(value ? "true" : "false"); }

inline void AppendPoint(std::string& out, Point const& point)
{
    out.push_back('[');
    AppendNumber(out, point.x, 2);
    out.push_back(',');
    AppendNumber(out, point.y, 2);
    out.push_back(',');
    AppendNumber(out, point.z, 2);
    out.push_back(']');
}

// Inside the unit's height band against the subject: |unit.z - s.z| <= band; every height without a band
inline bool InBand(Unit const& unit, float selfZ)
{
    return unit.band >= NO_BAND || std::fabs(unit.z - selfZ) <= unit.band;
}

inline std::string HeaderLine(Header const& header)
{
    std::string out = "{\"type\":\"scene\",\"v\":";
    AppendInteger(out, VERSION);
    out.append(",\"session\":");
    AppendText(out, header.session);
    out.append(",\"subject\":");
    AppendText(out, header.subject);
    out.append(",\"who\":");
    AppendText(out, header.who);
    out.append(",\"map\":");
    AppendInteger(out, header.map);
    out.append(",\"instance\":");
    AppendInteger(out, header.instance);
    out.append(",\"core\":");
    AppendText(out, header.core);
    out.append(",\"intervalMs\":");
    AppendInteger(out, INTERVAL_MS);
    out.push_back('}');
    return out;
}

inline void AppendUnit(std::string& out, Unit const& unit, float selfZ)
{
    out.append("{\"guid\":");
    AppendGuid(out, unit.guid);
    out.append(",\"entry\":");
    AppendInteger(out, unit.entry);
    out.append(",\"levelDiff\":");
    AppendInteger(out, unit.levelDiff);
    out.append(",\"rank\":");
    AppendWord(out, unit.rank);
    out.append(",\"side\":");
    AppendWord(out, unit.side);
    out.append(",\"x\":");
    AppendNumber(out, unit.x, 2);
    out.append(",\"y\":");
    AppendNumber(out, unit.y, 2);
    out.append(",\"z\":");
    AppendNumber(out, unit.z, 2);
    out.append(",\"home\":");
    AppendPoint(out, unit.homePoint);
    out.append(",\"reach\":");
    AppendNumber(out, unit.reach, 2);
    out.append(",\"band\":");
    if (unit.band >= NO_BAND)
        out.append("null");
    else
        AppendNumber(out, unit.band, 2);
    out.append(",\"inBand\":");
    AppendBool(out, InBand(unit, selfZ));
    out.append(",\"sight\":");
    AppendBool(out, unit.sight);
    out.append(",\"endSees\":");
    AppendBool(out, unit.endSees);
    out.append(",\"motion\":");
    AppendWord(out, unit.motion);
    out.append(",\"wander\":");
    AppendNumber(out, unit.wander, 2);
    out.append(",\"route\":[");
    for (std::size_t i = 0; i < unit.routeCount && i < ROUTE_POINTS; ++i)
    {
        if (i)
            out.push_back(',');
        out.push_back('[');
        AppendNumber(out, unit.routeX[i], 2);
        out.push_back(',');
        AppendNumber(out, unit.routeY[i], 2);
        out.push_back(']');
    }
    out.append("],\"fights\":");
    if (unit.fights)
        AppendGuid(out, unit.fights);
    else
        out.push_back('0');
    out.append(",\"answer\":");
    AppendWord(out, unit.answer);
    out.push_back('}');
}

// One frame's line (no line end)
inline void AppendFrame(std::string& out, Frame const& frame)
{
    Self const& s = frame.self;
    out.append("{\"type\":\"frame\",\"t\":");
    AppendInteger(out, frame.t);
    out.append(",\"s\":{\"guid\":");
    AppendGuid(out, s.guid);
    out.append(",\"level\":");
    AppendInteger(out, static_cast<unsigned>(s.level));
    out.append(",\"x\":");
    AppendNumber(out, s.x, 2);
    out.append(",\"y\":");
    AppendNumber(out, s.y, 2);
    out.append(",\"z\":");
    AppendNumber(out, s.z, 2);
    out.append(",\"o\":");
    AppendNumber(out, s.o, 3);
    out.append(",\"speed\":");
    AppendNumber(out, s.speed, 2);
    out.append(",\"hp\":");
    AppendNumber(out, s.hp, 1);
    out.append(",\"mounted\":");
    AppendBool(out, s.mounted);
    out.append(",\"fight\":");
    AppendBool(out, s.fight);
    out.append("},\"way\":[");
    for (std::size_t i = 0; i < frame.wayCount && i < WAY_POINTS; ++i)
    {
        if (i)
            out.push_back(',');
        AppendPoint(out, frame.way[i]);
    }
    out.append("],\"goal\":");
    if (frame.hasGoal)
        AppendPoint(out, frame.goal);
    else
        out.append("null");
    out.append(",\"held\":{\"layer\":");
    AppendWord(out, frame.layer);
    out.append(",\"walk\":");
    if (frame.walkAnswer.empty())
        out.append("null");
    else
    {
        out.append("{\"answer\":");
        AppendText(out, frame.walkAnswer);
        out.append(",\"guid\":");
        AppendGuid(out, frame.walkGuid);
        out.push_back('}');
    }
    out.append(",\"status\":");
    AppendWord(out, frame.status);
    out.append(",\"order\":");
    AppendWord(out, frame.order);
    out.append("},\"dec\":[");
    for (std::size_t i = 0; i < frame.decisionCount && i < DECISIONS_MAX; ++i)
    {
        Decision const& decision = frame.decisions[i];
        if (i)
            out.push_back(',');
        out.append("{\"kind\":");
        AppendText(out, decision.kind);
        out.append(",\"choice\":");
        AppendText(out, decision.choice);
        out.append(",\"reason\":");
        AppendText(out, decision.reason);
        out.append(",\"value\":");
        AppendNumber(out, decision.value, 2);
        out.push_back('}');
    }
    out.append("],\"units\":[");
    for (std::size_t i = 0; i < frame.unitCount && i < UNITS_MAX; ++i)
    {
        if (i)
            out.push_back(',');
        AppendUnit(out, frame.units[i], s.z);
    }
    out.append("]}");
}

// The header and one line per frame (a vector of a ring's copy or a pile's deque); false when the stream failed
template <class Frames>
bool WriteFile(std::ostream& out, Header const& header, Frames const& frames)
{
    std::string line = HeaderLine(header);
    line.push_back('\n');
    out.write(line.data(), static_cast<std::streamsize>(line.size()));
    for (Frame const& frame : frames)
    {
        line.clear();
        AppendFrame(line, frame);
        line.push_back('\n');
        out.write(line.data(), static_cast<std::streamsize>(line.size()));
    }
    out.flush();
    return static_cast<bool>(out);
}

// A file name's part: [A-Za-z0-9_-] kept, everything else dropped, at most FILE_NAME_MAX characters
inline std::string SafeName(std::string_view text)
{
    std::string out;
    for (char const c : text)
    {
        if (out.size() >= FILE_NAME_MAX)
            break;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')
            out.push_back(c);
    }
    return out;
}

// "yyyymmdd-hhmmss" of UTC ms since the epoch (days to a civil date: H. Hinnant's algorithm)
inline std::string UtcStamp(std::uint64_t ms)
{
    std::int64_t const seconds = static_cast<std::int64_t>(ms / 1000);
    std::int64_t const days = seconds / 86400;
    std::int64_t const inDay = seconds % 86400;
    std::int64_t const z = days + 719468;
    std::int64_t const era = z / 146097;
    std::int64_t const doe = z - era * 146097;
    std::int64_t const yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    std::int64_t const doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    std::int64_t const mp = (5 * doy + 2) / 153;
    std::int64_t const day = doy - (153 * mp + 2) / 5 + 1;
    std::int64_t const month = mp < 10 ? mp + 3 : mp - 9;
    std::int64_t const year = yoe + era * 400 + (month <= 2 ? 1 : 0);
    std::int64_t const parts[] = {year, month, day, inDay / 3600, (inDay / 60) % 60, inDay % 60};
    std::string out;
    for (std::size_t i = 0; i < 6; ++i)
    {
        if (i == 3)
            out.push_back('-');
        std::string digits = std::to_string(parts[i]);
        if (i > 0 && digits.size() < 2)
            digits.insert(digits.begin(), '0');
        out += digits;
    }
    return out;
}

// "<utc>-<subject>[-<name>].jsonl": the subject's name (a player's file names "player") and the trigger's name, each
// sanitised; an empty name is left out
inline std::string FileName(std::uint64_t ms, std::string_view subject, std::string_view name)
{
    std::string who = SafeName(subject);
    std::string out = UtcStamp(ms) + "-" + (who.empty() ? std::string("unnamed") : who);
    std::string const label = SafeName(name);
    if (!label.empty())
        out += "-" + label;
    return out + ".jsonl";
}
}  // namespace SceneFormat

#endif
