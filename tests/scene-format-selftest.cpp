/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of the scene's recording format (src/Bot/Debug/SceneFormat.h, awareness-3 AT3a): the frames' beat on
// uneven server ticks and after a gap, the ring's five minutes, the header and frame lines of the file contract, the
// escapes, the file name. With a path argument it also writes a sample scene file (a bot walking among three units)
// for tools/awareness/scene.js.
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Bot/Debug tests/scene-format-selftest.cpp
//   node tools/selftests.js --only scene-format (hub)

#include <cstdint>
#include <cstdio>
#include <deque>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "SceneFormat.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, char const* what, std::string const& detail = {})
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    std::printf("FAIL %s %s\n", what, detail.c_str());
}

bool Has(std::string const& text, std::string const& part) { return text.find(part) != std::string::npos; }

// Frames counted over `spanMs` of ticks `stepMs` apart, starting at `startMs` (a wrapping clock)
std::size_t FramesOver(std::uint32_t startMs, std::uint32_t stepMs, std::uint32_t spanMs)
{
    SceneFormat::Clock clock;
    std::size_t frames = 0;
    for (std::uint32_t t = 0; t <= spanMs; t += stepMs)
        frames += SceneFormat::Due(clock, startMs + t) ? 1 : 0;
    return frames;
}

void TestBeat()
{
    // T1: 30 s on 50, 70 and 100 ms ticks gives 60 frames (61 with the first), the exit's 55 with room
    for (std::uint32_t const step : {50u, 70u, 100u, 30u})
    {
        std::size_t const frames = FramesOver(1000, step, 30000);
        Check(frames >= 59 && frames <= 61, "beat: frames in 30 s",
              std::to_string(step) + " ms ticks: " + std::to_string(frames));
    }
    // A tick past the beat keeps the beat (no drift): ticks at 0, 520, 1010, 1530 give frames at each
    SceneFormat::Clock clock;
    Check(SceneFormat::Due(clock, 0), "beat: the first tick takes a frame");
    Check(!SceneFormat::Due(clock, 490), "beat: no frame before the beat");
    Check(SceneFormat::Due(clock, 520), "beat: a late tick takes the frame");
    Check(clock.nextMs == 1000, "beat: the next beat stays on the grid", std::to_string(clock.nextMs));
    Check(SceneFormat::Due(clock, 1010), "beat: the next one too");
    // A gap of whole intervals (a teleport) starts the beat again, no burst of frames
    Check(SceneFormat::Due(clock, 4000), "beat: the frame after a gap");
    Check(clock.nextMs == 4500, "beat: the beat starts again at the gap's end", std::to_string(clock.nextMs));
    Check(!SceneFormat::Due(clock, 4050), "beat: no burst after a gap");
    // The ms clock wraps (getMSTime): still 60 frames
    std::size_t const wrapped = FramesOver(0xFFFFFFFFu - 10000u, 50, 30000);
    Check(wrapped >= 59 && wrapped <= 61, "beat: across the clock's wrap", std::to_string(wrapped));
}

void TestRing()
{
    SceneFormat::Ring ring(4);
    Check(ring.Count() == 0 && ring.Ordered().empty(), "ring: empty at first");
    for (std::uint64_t t = 1; t <= 6; ++t)
    {
        SceneFormat::Frame& frame = ring.Next();
        frame.t = t;
        frame.unitCount = 1;
        frame.order = "order " + std::to_string(t);
    }
    std::vector<SceneFormat::Frame> const frames = ring.Ordered();
    Check(ring.Count() == 4 && frames.size() == 4, "ring: keeps its size", std::to_string(frames.size()));
    Check(frames.front().t == 3 && frames.back().t == 6, "ring: the oldest first, the newest last",
          std::to_string(frames.front().t) + ".." + std::to_string(frames.back().t));
    SceneFormat::Frame& again = ring.Next();
    Check(again.t == 0 && again.unitCount == 0 && again.order.empty(), "ring: a slot taken again is cleared");
    SceneFormat::Ring full;
    Check(full.Count() == 0, "ring: the default ring starts empty");
    for (std::size_t i = 0; i < SceneFormat::RING_FRAMES + 5; ++i)
        full.Next().t = i;
    Check(full.Count() == 600 && full.Ordered().front().t == 5, "ring: five minutes are 600 frames");
}

void TestPile()
{
    SceneFormat::Pile pile(3);
    Check(pile.Count() == 0 && !pile.Full(), "pile: empty at first");
    SceneFormat::Frame const* first = nullptr;
    for (std::uint64_t t = 1; t <= 3; ++t)
    {
        SceneFormat::Frame* const frame = pile.Next();
        Check(frame != nullptr, "pile: a frame until the cap");
        if (!frame)
            return;
        frame->t = t;
        first = first ? first : frame;
    }
    Check(first->t == 1, "pile: a frame stays where it was taken");
    Check(pile.Full() && !pile.Next() && pile.Count() == 3, "pile: full at the cap, no frame more");
    std::deque<SceneFormat::Frame> const taken = pile.Take();
    Check(taken.size() == 3 && taken.front().t == 1 && taken.back().t == 3, "pile: taken in order");
    Check(pile.Count() == 0 && !pile.Full(), "pile: empty after the take");
    Check(SceneFormat::PLAYER_FRAMES * SceneFormat::INTERVAL_MS == 30u * 60u * 1000u, "pile: thirty minutes");
    std::ostringstream out;
    SceneFormat::Header header;
    header.subject = "player";
    Check(SceneFormat::WriteFile(out, header, taken) && Has(out.str(), "\"subject\":\"player\""),
          "pile: written as a file");
}

SceneFormat::Frame SampleFrame(std::uint64_t t, float x)
{
    SceneFormat::Frame frame;
    frame.t = t;
    frame.self = {0x0000000000001234ull, 12, x, -830.5f, 169.6f, 1.571f, 7.0f, 88.5f, false, false};
    frame.wayCount = 2;
    frame.way[0] = {x, -800.0f, 170.0f};
    frame.way[1] = {x, -790.0f, 171.0f};
    frame.hasGoal = true;
    frame.goal = {x, -790.0f, 171.0f};
    frame.layer = "held";
    frame.walkAnswer = "wait";
    frame.walkGuid = 0xF130000000012345ull;
    frame.status = "do_quest";
    frame.order = "kill, quest 42 \"The \\ Title\"";
    frame.decisionCount = 1;
    frame.decisions[0] = {"target", "Wolf", "leave", 2.5f};
    frame.unitCount = 3;
    SceneFormat::Unit& wolf = frame.units[0];
    wolf.guid = 0xF130000000012345ull;
    wolf.entry = 299;
    wolf.levelDiff = -2;
    wolf.rank = "normal";
    wolf.side = "enemy";
    wolf.x = x + 10.0f;
    wolf.y = -820.0f;
    wolf.z = 168.0f;
    wolf.homePoint = {x + 12.0f, -821.0f, 168.2f};
    wolf.reach = 14.5f;
    wolf.band = 4.5f;
    wolf.motion = "wandering";
    wolf.wander = 5.0f;
    wolf.answer = "wait";
    SceneFormat::Unit& bat = frame.units[1];
    bat.guid = 0xF130000000054321ull;
    bat.entry = 1554;
    bat.rank = "elite";
    bat.side = "enemy";
    bat.x = x - 5.0f;
    bat.y = -810.0f;
    bat.z = 190.0f;
    bat.band = SceneFormat::NO_BAND;  // a flyer: every height
    bat.sight = false;
    bat.motion = "path";
    bat.routeCount = 2;
    bat.routeX = {x - 4.0f, x - 3.0f, 0.0f};
    bat.routeY = {-809.0f, -808.0f, 0.0f};
    bat.fights = 0x0000000000001234ull;
    SceneFormat::Unit& guard = frame.units[2];
    guard.guid = 0xF130000000099999ull;
    guard.entry = 68;
    guard.rank = "normal";
    guard.side = "ally";
    guard.x = x;
    guard.y = -850.0f;
    guard.z = 140.0f;  // 29.6 below: outside its band
    guard.band = 4.0f;
    guard.motion = "standing";
    return frame;
}

void TestLines()
{
    SceneFormat::Header header;
    header.session = "20261215-101500-lab10";
    header.who = "Botname";
    header.map = 0;
    header.instance = 0;
    header.core = "abc123";
    std::string const head = SceneFormat::HeaderLine(header);
    Check(head ==
              "{\"type\":\"scene\",\"v\":1,\"session\":\"20261215-101500-lab10\",\"subject\":\"bot\",\"who\":"
              "\"Botname\",\"map\":0,\"instance\":0,\"core\":\"abc123\",\"intervalMs\":500}",
          "header: the contract's line", head);

    std::string line;
    SceneFormat::AppendFrame(line, SampleFrame(1765793700123ull, -11360.0f));
    for (char const* part :
         {"{\"type\":\"frame\",\"t\":1765793700123,\"s\":{\"guid\":\"4660\",\"level\":12,\"x\":-11360.00,"
          "\"y\":-830.50,\"z\":169.60,\"o\":1.571,\"speed\":7.00,\"hp\":88.5,\"mounted\":false,\"fight\":false}",
          "\"way\":[[-11360.00,-800.00,170.00],[-11360.00,-790.00,171.00]],\"goal\":[-11360.00,-790.00,171.00]",
          "\"held\":{\"layer\":\"held\",\"walk\":{\"answer\":\"wait\",\"guid\":\"17379390962022818629\"},"
          "\"status\":\"do_quest\",\"order\":\"kill, quest 42 \\\"The \\\\ Title\\\"\"}",
          "\"dec\":[{\"kind\":\"target\",\"choice\":\"Wolf\",\"reason\":\"leave\",\"value\":2.50}]",
          "\"home\":[-11348.00,-821.00,168.20],\"reach\":14.50,\"band\":4.50,\"inBand\":true,\"sight\":true",
          "\"motion\":\"wandering\",\"wander\":5.00,\"route\":[],\"fights\":0,\"answer\":\"wait\"}",
          "\"band\":null,\"inBand\":true,\"sight\":false",
          "\"route\":[[-11364.00,-809.00],[-11363.00,-808.00]],\"fights\":\"4660\",\"answer\":null",
          "\"band\":4.00,\"inBand\":false"})
        Check(Has(line, part), "frame: holds", std::string(part) + "\n  in " + line);
    Check(line.back() == '}' && line.find('\n') == std::string::npos, "frame: one line");

    // A player's frame (AT3b's subject): no way, no goal, nothing holds it, no decisions
    SceneFormat::Frame player;
    player.t = 5;
    std::string playerLine;
    SceneFormat::AppendFrame(playerLine, player);
    Check(Has(playerLine,
              "\"way\":[],\"goal\":null,\"held\":{\"layer\":null,\"walk\":null,\"status\":null,"
              "\"order\":null},\"dec\":[],\"units\":[]}"),
          "frame: a player's empty parts", playerLine);

    std::string escaped;
    SceneFormat::AppendText(escaped, std::string_view("a\"b\\c\nd\x01", 8));
    Check(escaped == "\"a\\\"b\\\\c\\u000ad\\u0001\"", "text: escapes", escaped);
    std::string number;
    SceneFormat::AppendNumber(number, std::nanf(""), 2);
    Check(number == "null", "number: not finite is null", number);
}

void TestNames()
{
    Check(SceneFormat::SafeName("lab one/../x") == "labonex", "name: no path parts",
          SceneFormat::SafeName("lab one/../x"));
    Check(SceneFormat::SafeName("a b-c_d!") == "ab-c_d", "name: only [A-Za-z0-9_-]", SceneFormat::SafeName("a b-c_d!"));
    Check(SceneFormat::SafeName(std::string(60, 'x')).size() == SceneFormat::FILE_NAME_MAX, "name: at most 40");
    // 2026-12-15 10:15:00.250 UTC
    Check(SceneFormat::UtcStamp(1797329700250ull) == "20261215-101500", "stamp: UTC",
          SceneFormat::UtcStamp(1797329700250ull));
    Check(SceneFormat::UtcStamp(951782400000ull) == "20000229-000000", "stamp: a leap day",
          SceneFormat::UtcStamp(951782400000ull));
    Check(SceneFormat::FileName(1797329700250ull, "Botname", "lab mark!") == "20261215-101500-Botname-labmark.jsonl",
          "file: name", SceneFormat::FileName(1797329700250ull, "Botname", "lab mark!"));
    Check(SceneFormat::FileName(1797329700250ull, "Botname", "") == "20261215-101500-Botname.jsonl", "file: no name");
}

void TestFile(char const* samplePath)
{
    SceneFormat::Header header;
    header.session = "selftest";
    header.who = "Botname";
    header.core = "selftest";
    std::vector<SceneFormat::Frame> frames;
    for (std::size_t i = 0; i < 70; ++i)
        frames.push_back(SampleFrame(1797329700000ull + i * SceneFormat::INTERVAL_MS, -11360.0f + 0.5f * i));
    std::ostringstream out;
    Check(SceneFormat::WriteFile(out, header, frames), "file: written");
    std::string const text = out.str();
    std::size_t lines = 0;
    for (char const c : text)
        lines += c == '\n' ? 1 : 0;
    Check(lines == 71, "file: the header and a line per frame", std::to_string(lines));
    if (!samplePath)
        return;
    std::ofstream file(samplePath, std::ios::binary | std::ios::trunc);
    Check(SceneFormat::WriteFile(file, header, frames), "file: the sample written", samplePath);
    std::printf("scene-format: sample of %zu frames in %s\n", frames.size(), samplePath);
}
}  // namespace

int main(int argc, char** argv)
{
    TestBeat();
    TestRing();
    TestPile();
    TestLines();
    TestNames();
    TestFile(argc > 1 ? argv[1] : nullptr);
    std::printf("scene-format: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
