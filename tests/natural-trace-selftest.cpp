// Standalone check of the natural tracer's buffer and its two file formats (src/Bot/NaturalTraceBuffer.h). Run from
// the repository root.
#include <algorithm>
#include <atomic>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "NaturalTraceBuffer.h"
#include "StringFormat.h"

namespace
{
using namespace NaturalTraceBuffer;

int passed = 0;
int failed = 0;

void Check(bool condition, std::string const& name)
{
    if (condition)
    {
        ++passed;
        return;
    }

    ++failed;
    std::cout << "FAIL: " << name << "\n";
}

// Two units under a clock that wraps, then the row cap
void CheckTracer()
{
    // A fake clock that wraps during the test, and a sink that keeps the batches
    std::atomic<uint32> live{0};
    std::vector<Batch> out;
    uint32 clock = 0xFFFFFF00u;
    auto tracer = std::make_unique<Tracer>(
        live, [&out](Batch&& batch) { out.push_back(std::move(batch)); }, [&clock]() { return clock; });
    uint64 const botA = 101;
    uint64 const playerB = 102;
    uint64 const extra = 103;
    std::string const matchId = "selftest-20261027000000-1";
    PlacePtr const jsonl = std::make_shared<Place const>(Place{"d/", "20261027", false, "", "", 0});
    Row startBot;
    startBot.Source = "harness";
    startBot.Side = 'A';
    startBot.Spell = 8;
    startBot.Flag = true;
    Row startPlayer;
    startPlayer.Source = "gm";
    startPlayer.Spell = 1;

    Check(!tracer->Marked(botA) && !live.load(), "nothing traced: the hooks stop at the flag");
    Check(tracer->Add(botA, matchId, jsonl, startBot, 2, 100, 100000) == AddResult::Added &&
              tracer->Add(playerB, matchId, jsonl, startPlayer, 2, 100, 100000) == AddResult::Added &&
              live.load() == 2 && tracer->Marked(botA) && tracer->Marked(playerB),
          "two units traced, marked, counted");
    Check(tracer->Add(extra, matchId, jsonl, startBot, 2, 100, 100000) == AddResult::Full &&
              tracer->Add(botA, matchId, jsonl, startBot, 2, 100, 100000) == AddResult::Exists &&
              !tracer->Marked(extra),
          "MaxUnits and a second trace of a unit are refused");

    // The bot is updated every 30 ms for 3 s (a target from 1500 ms, a cast from 990 to 1980 ms); the player
    // (the non-bot path: the same sampler) every 250 ms, slower than the slots
    uint32 const base = clock;
    for (uint32 step = 0; step <= 100; ++step)
    {
        clock = base + step * 30;
        uint64 const target = step * 30 >= 1500 ? 7 : 0;
        tracer->Offer(botA, target, [step](Row& row) { row.X = static_cast<float>(step); });
        if (step * 30 == 990)
        {
            Row cast;
            cast.Kind = RowKind::CastStart;
            cast.Spell = 116;
            cast.Extra = 990;
            tracer->Event(botA, cast);
        }

        if (step * 30 == 1980)
        {
            Row finish;
            finish.Kind = RowKind::CastFinish;
            finish.Spell = 116;
            tracer->Event(botA, finish);
        }
    }

    for (uint32 step = 0; step <= 12; ++step)
    {
        clock = base + step * 250;
        tracer->Offer(playerB, 0, [](Row& row) { row.Health = 100; });
        Row move;
        move.Kind = RowKind::Move;
        move.Extra = 0xEE;
        tracer->Event(playerB, move);
    }

    Check(!tracer->Offer(extra, 0, [](Row&) {}), "an untraced unit is not sampled");
    Check(tracer->EndMatch(matchId) == 2 && !live.load() && !tracer->Marked(botA) && !tracer->Marked(playerB),
          "the match end closes both traces and clears the marks");

    std::unordered_map<uint64, std::vector<Row>> rows;
    for (Batch const& batch : out)
    {
        for (Row const& row : batch.Rows)
            rows[row.Guid].push_back(row);
    }

    auto count = [](std::vector<Row> const& list, RowKind kind)
    { return std::count_if(list.begin(), list.end(), [kind](Row const& row) { return row.Kind == kind; }); };
    std::vector<Row> const& a = rows[botA];
    std::vector<Row> const& b = rows[playerB];
    Check(count(a, RowKind::Pos) == 31,
          Acore::StringFormat("bot: 31 pos rows in 3 s at 30 ms updates (got {})", count(a, RowKind::Pos)));
    Check(count(b, RowKind::Pos) == 13 && count(b, RowKind::Move) == 13,
          "player: one pos row per 250 ms update (missed slots not back-filled), 13 mv rows");

    bool ordered = true;
    bool oneSlot = true;
    bool onTime = true;
    for (std::vector<Row> const* list : {&a, &b})
    {
        int64 lastSlot = -1;
        for (size_t index = 0; index < list->size(); ++index)
        {
            Row const& row = (*list)[index];
            if (index && row.Ms < (*list)[index - 1].Ms)
                ordered = false;

            if (row.Kind != RowKind::Pos)
                continue;

            int64 const slot = row.Ms / 100;
            if (slot <= lastSlot)
                oneSlot = false;

            if (list == &a && row.Ms - slot * 100 >= 30)
                onTime = false;

            lastSlot = slot;
        }
    }

    Check(ordered, "rows of a unit never go back in time (across the clock wrap)");
    Check(oneSlot, "at most one pos row per 100 ms slot");
    Check(onTime, "a pos row is taken at the first update in its slot");
    Check(!a.empty() && a.front().Kind == RowKind::Start && a.back().Kind == RowKind::End && a.back().Extra == 35,
          Acore::StringFormat("the trace opens with start and closes with end (rows {})",
                              a.empty() ? 0 : a.back().Extra));

    auto find = [](std::vector<Row> const& list, RowKind kind)
    {
        auto const itr = std::find_if(list.begin(), list.end(), [kind](Row const& row) { return row.Kind == kind; });
        return itr == list.end() ? -1 : static_cast<int64>(itr - list.begin());
    };
    int64 const castStart = find(a, RowKind::CastStart);
    int64 const castFinish = find(a, RowKind::CastFinish);
    int64 const target = find(a, RowKind::Target);
    Check(castStart >= 0 && castFinish > castStart && a[castStart].Ms == 990 && a[castFinish].Ms == 1980,
          "cast start before its finish, at their times");
    Check(target >= 0 && a[target].Ms == 1500 && a[target].Target == 7 && count(a, RowKind::Target) == 1 &&
              a[target + 1].Kind == RowKind::Pos && a[target + 1].Ms == 1500,
          "one target change row, before the pos row of its update");

    // The row cap: 5 rows kept, one truncated row, the rest counted
    out.clear();
    clock = base;
    tracer->Add(extra, "", jsonl, startPlayer, 2, 100, 5);
    for (uint32 step = 0; step < 20; ++step)
    {
        clock = base + step * 100;
        tracer->Offer(extra, 0, [](Row&) {});
    }

    tracer->Clear();
    std::vector<Row> capped;
    for (Batch const& batch : out)
        capped.insert(capped.end(), batch.Rows.begin(), batch.Rows.end());

    Check(capped.size() == 7 && capped[5].Kind == RowKind::Truncated && capped[6].Kind == RowKind::End &&
              capped[6].Extra == 5 && capped[6].Extra2 == 16,
          "the row cap keeps 5 rows, then a truncated row; the end row counts the dropped ones");
}

// The rows of the format's fixture (the hub's FIXTURE_ROWS in tools/lib/natural-trace.js): every kind once
std::vector<Row> FixtureRows()
{
    auto make = [](RowKind kind, uint32 ms)
    {
        Row row;
        row.Kind = kind;
        row.Ms = ms;
        row.Guid = 2111;
        return row;
    };
    std::vector<Row> rows;
    Row row = make(RowKind::Start, 0);
    row.Source = "organic";
    row.Side = 'A';
    row.Spell = 1;
    row.Flag = true;
    row.Extra = 100;
    row.Skill = 70;
    rows.push_back(row);
    row = make(RowKind::Target, 0);
    row.Target = 1326;
    rows.push_back(row);
    row = make(RowKind::Pos, 0);
    row.X = 1277.87f;
    row.Y = 1744.9f;
    row.Z = 32.5f;
    row.Speed = 7.0f;
    row.Target = 1326;
    row.Health = 100;
    row.Extra = -1;
    row.Extra2 = -1;
    rows.push_back(row);
    row = make(RowKind::Pos, 101);
    row.X = -14297.2f;
    row.Y = 6292.66f;
    row.Z = -52.15f;
    row.O = -3.139f;
    row.MoveFlags = 134218241;
    row.Moving = true;
    row.Spline = true;
    row.Speed = 8.33f;
    row.Target = 5953;
    row.Victim = 31;
    row.Health = 57;
    row.Spell = 42842;
    row.CastState = 1;
    row.Extra = 1877;
    row.Extra2 = 7913;
    rows.push_back(row);
    row = make(RowKind::CastStart, 1836);
    row.Spell = 42842;
    row.Target = 31;
    row.Extra = 1877;
    rows.push_back(row);
    row = make(RowKind::CastFinish, 1900);
    row.Spell = 31818;
    rows.push_back(row);
    row = make(RowKind::Cancel, 2000);
    row.Spell = 47450;
    rows.push_back(row);
    row = make(RowKind::Interrupt, 2001);
    row.Spell = 47450;
    rows.push_back(row);
    row = make(RowKind::Move, 2002);
    row.Extra = 181;
    row.MoveFlags = 1;
    row.X = 1.5f;
    row.Y = -2.25f;
    row.O = 6.258f;
    rows.push_back(row);
    rows.push_back(make(RowKind::Truncated, 2003));
    row = make(RowKind::Press, 2004);
    row.Spell = 42842;
    row.Extra = 1500;
    row.Extra2 = 1877;
    rows.push_back(row);
    row = make(RowKind::End, 5306);
    row.Extra = 55;
    rows.push_back(row);
    return rows;
}

void CheckJson()
{
    std::vector<std::string> const expected = {
        R"({"t":0,"k":"start","u":2111,"m":"m-1","src":"organic","side":"A","cls":1,"bot":true,"iv":100,"sk":70})",
        R"({"t":0,"k":"target","u":2111,"m":"m-1","tg":1326})",
        R"({"t":0,"k":"pos","u":2111,"m":"m-1","x":1277.87,"y":1744.90,"z":32.50,"o":0.000,"mf":0,"mov":false,)"
        R"("spl":false,"run":7.00,"tg":1326,"vi":0,"hp":100,"cs":0,"st":0,"ce":null,"cr":null})",
        R"({"t":101,"k":"pos","u":2111,"m":"m-1","x":-14297.20,"y":6292.66,"z":-52.15,"o":-3.139,"mf":134218241,)"
        R"("mov":true,"spl":true,"run":8.33,"tg":5953,"vi":31,"hp":57,"cs":42842,"st":1,"ce":1877,"cr":7913})",
        R"({"t":1836,"k":"cast_start","u":2111,"m":"m-1","s":42842,"tg":31,"ct":1877})",
        R"({"t":1900,"k":"cast_finish","u":2111,"m":"m-1","s":31818,"tg":0})",
        R"({"t":2000,"k":"cancel","u":2111,"m":"m-1","s":47450,"self":false})",
        R"({"t":2001,"k":"interrupt","u":2111,"m":"m-1","s":47450})",
        R"({"t":2002,"k":"mv","u":2111,"m":"m-1","op":181,"mf":1,"x":1.50,"y":-2.25,"z":0.00,"o":6.258})",
        R"({"t":2003,"k":"truncated","u":2111,"m":"m-1"})",
        R"({"t":2004,"k":"press","u":2111,"m":"m-1","s":42842,"gc":1500,"bz":1877})",
        R"({"t":5306,"k":"end","u":2111,"m":"m-1","rows":55,"dropped":0})"};
    Batch batch;
    batch.Rows = FixtureRows();
    std::string text;
    for (size_t index = 0; index < expected.size() && index < batch.Rows.size(); ++index)
    {
        std::string const json = RowJson(batch.Rows[index], "\"m-1\"");
        Check(json == expected[index], "json row: " + json);
        text += expected[index] + "\n";
    }

    Check(BatchText(batch, "\"m-1\"") == text, "a batch is one line a row");

    Row press;
    press.Kind = RowKind::Press;
    press.Hold = 120;
    press.Waited = 35;
    Check(RowJson(press, "\"\"") == R"({"t":0,"k":"press","u":0,"m":"","s":0,"gc":0,"bz":0,"hd":120,"wl":35})",
          "a held button says its hold and its wait");
}

// The binary format: the fixture byte for byte
void CheckBinary()
{
    std::string const hex =
        "4e54524301000100d6010000d8ef5e7ca10100006400000016006c6162312d32"
        "303236313032373036353931392d323604006c61623107006f7267616e69630b"
        "000573746172740900060373726308010003076f7267616e6963076861726e65"
        "737302676d047369646507010003636c7301010003626f740601000269760301"
        "0002736b0101000103706f732c000f01780564000179056400017a056400016f"
        "04e803026d66030100036d6f760601000373706c0601000372756e0264000274"
        "6703010002766903010002687001010002637303010002737401010002636509"
        "01000263720901000206746172676574040001027467030100030a636173745f"
        "73746172740c00030173030100027467030100026374050100040b636173745f"
        "66696e6973680800020173030100027467030100050663616e63656c05000201"
        "730301000473656c660601000609696e74657272757074040001017303010007"
        "026d76160006026f70030100026d6603010001780564000179056400017a0564"
        "00016f04e80308097472756e63617465640000000903656e6408000204726f77"
        "730301000764726f707065640301000a05707265737314000501730301000267"
        "6303010002627a03010002686409010002776c090100013f080000f000000000"
        "0000000000410101640000004602000000002e05000001000000002bf301009a"
        "a90200b20c00000000000000000000bc022e05000000000000640000000000ff"
        "ffffffffffffff0165000000282feaff129a0900a1ebffffbdf3010200080101"
        "4103411700001f000000395aa700000155070000e91e0000032c0700005aa700"
        "001f00000055070000046c0700004a7c00000000000005d00700005ab9000000"
        "06d10700005ab9000007d2070000b500000001000000960000001fffffff0000"
        "0000721808d30700000ad40700005aa70000dc05000055070000ffffffffffff"
        "ffff09ba1400003700000000000000";
    std::string expected;
    for (size_t index = 0; index + 1 < hex.size(); index += 2)
        expected.push_back(static_cast<char>(std::stoi(hex.substr(index, 2), nullptr, 16)));

    std::vector<Row> const rows = FixtureRows();
    std::string const header = HeaderBytes("lab1-20261027065919-26", "lab1", "organic", 100, UINT64_C(1793087959000));
    std::string const bytes = header + BlockBytes(rows);
    size_t differ = 0;
    while (differ < bytes.size() && differ < expected.size() && bytes[differ] == expected[differ])
        ++differ;

    Check(expected.size() == 719 && bytes == expected,
          Acore::StringFormat("the binary encoder writes the spec's 719-byte fixture ({} bytes, first difference "
                              "at {})",
                              bytes.size(), differ));
    Check(header.size() == 470 && TraceFormatVersion == 1 && header[4] == 1 && header[5] == 0 && header[6] == 1 &&
              header[7] == 0 && header[8] == static_cast<char>(0xD6) && header[9] == 1,
          "the header says version 1 (never another), little endian, its own size");
}

void CheckPlaces()
{
    uint32 clock = 0;
    Row startBot;
    startBot.Source = "harness";
    Row startPlayer;
    startPlayer.Source = "gm";

    // One file per match: the units of a binary match share the first start's place; a GM trace has its own
    std::atomic<uint32> binaryLive{0};
    std::vector<Batch> binaryOut;
    Tracer binary(
        binaryLive, [&binaryOut](Batch&& batch) { binaryOut.push_back(std::move(batch)); },
        [&clock]() { return clock; });
    PlacePtr const first = std::make_shared<Place const>(Place{"r/lab1/2026-10-27/", "", true, "m-1.ntr", "lab1", 1});
    PlacePtr const later = std::make_shared<Place const>(Place{"r/lab1/2026-10-28/", "", true, "m-1.ntr", "lab1", 2});
    PlacePtr const gm = std::make_shared<Place const>(Place{"r/lab1/2026-10-28/", "", true, "gm-7-2.ntr", "lab1", 2});
    binary.Add(501, "m-1", first, startBot, 8, 100, 100000);
    binary.Add(502, "m-1", later, startPlayer, 8, 100, 100000);
    binary.Add(503, "", gm, startPlayer, 8, 100, 100000);
    bool const shared = binary.Matches() == 1;
    binary.EndMatch("m-1");
    bool const released = binary.Matches() == 0 && binaryLive.load() == 1;
    binary.Clear();
    bool samePlace = binaryOut.size() == 3;
    for (Batch const& batch : binaryOut)
    {
        uint64 const guid = batch.Rows.empty() ? 0 : batch.Rows.front().Guid;
        if (guid == 503)
            samePlace = samePlace && batch.Where == gm && batch.MatchId.empty();
        else
            samePlace = samePlace && batch.Where == first && batch.Interval == 100 &&
                        !std::strcmp(batch.Source, guid == 501 ? "harness" : "gm");
    }

    Check(shared && released && samePlace,
          "a binary match's units share its first place (day, header) until its last unit ends; a GM trace has "
          "its own");
    std::string const block = BlockBytes(binaryOut.front().Rows);
    Check(block.size() == BlockHeadBytes + 14 + 13 && block[0] == 1 &&
              static_cast<size_t>(static_cast<uint8>(block[BlockLengthAt])) == block.size() - BlockHeadBytes &&
              SafeName("a/b c:d") == "a_b_c_d" && SafeName(std::string(200, 'x')).size() == SafeNameLength &&
              SafeName("") == "_",
          "a block is type, unit, payload length and rows (start and end: 14 + 13 bytes); file names are safe");
}
}  // namespace

int main()
{
    CheckTracer();
    CheckJson();
    CheckBinary();
    CheckPlaces();
    std::cout << "natural-trace: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
