/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "NaturalTraceBuffer.h"

#include <cctype>
#include <cmath>
#include <cstring>
#include <limits>

#include "StringFormat.h"

namespace NaturalTraceBuffer
{
namespace
{
std::string Number(int32 value) { return value < 0 ? std::string("null") : std::to_string(value); }

std::string Bool(bool value) { return value ? "true" : "false"; }

constexpr uint16 TraceFormatLittleEndian = 1;
constexpr uint8 BlockRows = 1;
constexpr size_t HeaderSizeAt = 8;
constexpr uint8 KindCount = static_cast<uint8>(RowKind::Press) + 1;

enum FieldType : uint8
{
    FieldU8 = 1,
    FieldU16 = 2,
    FieldU32 = 3,
    FieldI16 = 4,
    FieldI32 = 5,
    FieldBool = 6,
    FieldChar = 7,
    FieldEnum = 8,
    FieldI32OrNull = 9
};

struct FieldDef
{
    char const* Name;
    FieldType Type;
    uint16 Scale;
};

// The values of the one enum field (start: src), in table order; "organic" is no longer written, but its number stays
std::array<char const*, 3> const SourceNames = {"organic", "harness", "gm"};

// The v1 field table by RowKind value (= kind id); PutRow writes the same fields in the same order
std::vector<FieldDef> const& KindFields(RowKind kind)
{
    static std::array<std::vector<FieldDef>, KindCount> const table = {{
        {{"src", FieldEnum, 1},
         {"side", FieldChar, 1},
         {"cls", FieldU8, 1},
         {"bot", FieldBool, 1},
         {"iv", FieldU32, 1},
         {"sk", FieldU8, 1}},
        {{"x", FieldI32, 100},
         {"y", FieldI32, 100},
         {"z", FieldI32, 100},
         {"o", FieldI16, 1000},
         {"mf", FieldU32, 1},
         {"mov", FieldBool, 1},
         {"spl", FieldBool, 1},
         {"run", FieldU16, 100},
         {"tg", FieldU32, 1},
         {"vi", FieldU32, 1},
         {"hp", FieldU8, 1},
         {"cs", FieldU32, 1},
         {"st", FieldU8, 1},
         {"ce", FieldI32OrNull, 1},
         {"cr", FieldI32OrNull, 1}},
        {{"tg", FieldU32, 1}},
        {{"s", FieldU32, 1}, {"tg", FieldU32, 1}, {"ct", FieldI32, 1}},
        {{"s", FieldU32, 1}, {"tg", FieldU32, 1}},
        {{"s", FieldU32, 1}, {"self", FieldBool, 1}},
        {{"s", FieldU32, 1}},
        {{"op", FieldU32, 1},
         {"mf", FieldU32, 1},
         {"x", FieldI32, 100},
         {"y", FieldI32, 100},
         {"z", FieldI32, 100},
         {"o", FieldI16, 1000}},
        {},
        {{"rows", FieldU32, 1}, {"dropped", FieldU32, 1}},
        {{"s", FieldU32, 1},
         {"gc", FieldU32, 1},
         {"bz", FieldU32, 1},
         {"hd", FieldI32OrNull, 1},
         {"wl", FieldI32OrNull, 1}},
    }};
    return table[static_cast<size_t>(kind)];
}

uint32 TypeBytes(FieldType type)
{
    switch (type)
    {
        case FieldU16:
        case FieldI16:
            return 2;
        case FieldU32:
        case FieldI32:
        case FieldI32OrNull:
            return 4;
        default:
            return 1;
    }
}

void PutU8(std::string& out, uint32 value) { out.push_back(static_cast<char>(value & 0xFF)); }

void PutU16(std::string& out, uint32 value)
{
    PutU8(out, value);
    PutU8(out, value >> 8);
}

void PutU32(std::string& out, uint32 value)
{
    PutU16(out, value & 0xFFFF);
    PutU16(out, value >> 16);
}

void PutU64(std::string& out, uint64 value)
{
    PutU32(out, static_cast<uint32>(value & 0xFFFFFFFFu));
    PutU32(out, static_cast<uint32>(value >> 32));
}

void SetU32(std::string& out, size_t at, uint32 value)
{
    for (size_t index = 0; index < 4; ++index)
        out[at + index] = static_cast<char>((value >> (8 * index)) & 0xFF);
}

// A length-prefixed UTF-8 string: u8 or (wide) u16 length; a longer text is cut
void PutString(std::string& out, std::string const& text, bool wide)
{
    size_t const length = std::min<size_t>(text.size(), wide ? 0xFFFF : 0xFF);
    if (wide)
        PutU16(out, static_cast<uint32>(length));
    else
        PutU8(out, static_cast<uint32>(length));

    out.append(text, 0, length);
}

// round(value * scale), half up as the hub's encoder, clamped to the field's range; NaN writes 0
int64 Scaled(float value, double scale, int64 low, int64 high)
{
    double const scaled = std::floor(static_cast<double>(value) * scale + 0.5);
    if (std::isnan(scaled))
        return 0;

    return static_cast<int64>(std::clamp(scaled, static_cast<double>(low), static_cast<double>(high)));
}

void PutI32(std::string& out, int32 value) { PutU32(out, static_cast<uint32>(value)); }

void PutCoordinate(std::string& out, float value)
{
    PutI32(out, static_cast<int32>(
                    Scaled(value, 100.0, std::numeric_limits<int32>::min(), std::numeric_limits<int32>::max())));
}

void PutFacing(std::string& out, float value)
{
    PutU16(out, static_cast<uint16>(static_cast<int16>(
                    Scaled(value, 1000.0, std::numeric_limits<int16>::min(), std::numeric_limits<int16>::max()))));
}

uint32 Counter(uint64 guid) { return static_cast<uint32>(std::min<uint64>(guid, 0xFFFFFFFFu)); }

// i32n: negative = null, written as -1
void PutOrNull(std::string& out, int32 value) { PutI32(out, value < 0 ? -1 : value); }

uint32 SourceIndex(char const* source)
{
    for (size_t index = 0; source && index < SourceNames.size(); ++index)
    {
        if (!std::strcmp(source, SourceNames[index]))
            return static_cast<uint32>(index);
    }

    return 0xFF;
}

// One row: u8 kind id, u32 t, the kind's payload (KindFields)
void PutRow(std::string& out, Row const& row)
{
    PutU8(out, static_cast<uint32>(row.Kind));
    PutU32(out, row.Ms);
    switch (row.Kind)
    {
        case RowKind::Start:
            PutU8(out, SourceIndex(row.Source));
            PutU8(out, static_cast<uint8>(row.Side));
            PutU8(out, std::min<uint32>(row.Spell, 0xFF));
            PutU8(out, row.Flag ? 1 : 0);
            PutU32(out, static_cast<uint32>(std::max<int32>(row.Extra, 0)));
            PutU8(out, row.Skill);
            break;
        case RowKind::Pos:
            PutCoordinate(out, row.X);
            PutCoordinate(out, row.Y);
            PutCoordinate(out, row.Z);
            PutFacing(out, row.O);
            PutU32(out, row.MoveFlags);
            PutU8(out, row.Moving ? 1 : 0);
            PutU8(out, row.Spline ? 1 : 0);
            PutU16(out, static_cast<uint32>(Scaled(row.Speed, 100.0, 0, 0xFFFF)));
            PutU32(out, Counter(row.Target));
            PutU32(out, Counter(row.Victim));
            PutU8(out, row.Health);
            PutU32(out, row.Spell);
            PutU8(out, row.CastState);
            PutOrNull(out, row.Extra);
            PutOrNull(out, row.Extra2);
            break;
        case RowKind::Target:
            PutU32(out, Counter(row.Target));
            break;
        case RowKind::CastStart:
            PutU32(out, row.Spell);
            PutU32(out, Counter(row.Target));
            PutI32(out, row.Extra);
            break;
        case RowKind::CastFinish:
            PutU32(out, row.Spell);
            PutU32(out, Counter(row.Target));
            break;
        case RowKind::Cancel:
            PutU32(out, row.Spell);
            PutU8(out, row.Flag ? 1 : 0);
            break;
        case RowKind::Interrupt:
            PutU32(out, row.Spell);
            break;
        case RowKind::Move:
            PutU32(out, static_cast<uint32>(row.Extra));
            PutU32(out, row.MoveFlags);
            PutCoordinate(out, row.X);
            PutCoordinate(out, row.Y);
            PutCoordinate(out, row.Z);
            PutFacing(out, row.O);
            break;
        case RowKind::Truncated:
            break;
        case RowKind::End:
            PutU32(out, static_cast<uint32>(std::max<int32>(row.Extra, 0)));
            PutU32(out, static_cast<uint32>(std::max<int32>(row.Extra2, 0)));
            break;
        case RowKind::Press:
            PutU32(out, row.Spell);
            PutU32(out, static_cast<uint32>(std::max<int32>(row.Extra, 0)));
            PutU32(out, static_cast<uint32>(std::max<int32>(row.Extra2, 0)));
            PutOrNull(out, row.Hold);
            PutOrNull(out, row.Waited);
            break;
    }
}
}  // namespace

char const* KindName(RowKind kind)
{
    switch (kind)
    {
        case RowKind::Start:
            return "start";
        case RowKind::Pos:
            return "pos";
        case RowKind::Target:
            return "target";
        case RowKind::CastStart:
            return "cast_start";
        case RowKind::CastFinish:
            return "cast_finish";
        case RowKind::Cancel:
            return "cancel";
        case RowKind::Interrupt:
            return "interrupt";
        case RowKind::Move:
            return "mv";
        case RowKind::Truncated:
            return "truncated";
        case RowKind::End:
            return "end";
        case RowKind::Press:
            return "press";
    }

    return "unknown";
}

std::string RowJson(Row const& row, std::string const& matchJson)
{
    std::string json = Acore::StringFormat("{{\"t\":{},\"k\":\"{}\",\"u\":{},\"m\":{}", row.Ms, KindName(row.Kind),
                                           row.Guid, matchJson);
    switch (row.Kind)
    {
        case RowKind::Start:
            json +=
                Acore::StringFormat(",\"src\":\"{}\",\"side\":{},\"cls\":{},\"bot\":{},\"iv\":{},\"sk\":{}", row.Source,
                                    row.Side ? "\"" + std::string(1, row.Side) + "\"" : std::string("null"), row.Spell,
                                    Bool(row.Flag), row.Extra, static_cast<uint32>(row.Skill));
            break;
        case RowKind::Pos:
            json += Acore::StringFormat(
                ",\"x\":{:.2f},\"y\":{:.2f},\"z\":{:.2f},\"o\":{:.3f},\"mf\":{},\"mov\":{},\"spl\":{},\"run\":{:.2f},"
                "\"tg\":{},\"vi\":{},\"hp\":{},\"cs\":{},\"st\":{},\"ce\":{},\"cr\":{}",
                row.X, row.Y, row.Z, row.O, row.MoveFlags, Bool(row.Moving), Bool(row.Spline), row.Speed, row.Target,
                row.Victim, static_cast<uint32>(row.Health), row.Spell, static_cast<uint32>(row.CastState),
                Number(row.Extra), Number(row.Extra2));
            break;
        case RowKind::Target:
            json += Acore::StringFormat(",\"tg\":{}", row.Target);
            break;
        case RowKind::CastStart:
            json += Acore::StringFormat(",\"s\":{},\"tg\":{},\"ct\":{}", row.Spell, row.Target, row.Extra);
            break;
        case RowKind::CastFinish:
            json += Acore::StringFormat(",\"s\":{},\"tg\":{}", row.Spell, row.Target);
            break;
        case RowKind::Cancel:
            json += Acore::StringFormat(",\"s\":{},\"self\":{}", row.Spell, Bool(row.Flag));
            break;
        case RowKind::Interrupt:
            json += Acore::StringFormat(",\"s\":{}", row.Spell);
            break;
        case RowKind::Move:
            json += Acore::StringFormat(",\"op\":{},\"mf\":{},\"x\":{:.2f},\"y\":{:.2f},\"z\":{:.2f},\"o\":{:.3f}",
                                        row.Extra, row.MoveFlags, row.X, row.Y, row.Z, row.O);
            break;
        case RowKind::Truncated:
            break;
        case RowKind::End:
            json += Acore::StringFormat(",\"rows\":{},\"dropped\":{}", row.Extra, row.Extra2);
            break;
        case RowKind::Press:
            json += Acore::StringFormat(",\"s\":{},\"gc\":{},\"bz\":{}", row.Spell, row.Extra, row.Extra2);
            if (row.Hold >= 0)
                json += Acore::StringFormat(",\"hd\":{}", row.Hold);

            if (row.Waited >= 0)
                json += Acore::StringFormat(",\"wl\":{}", row.Waited);
            break;
    }

    json += '}';
    return json;
}

std::string BatchText(Batch const& batch, std::string const& matchJson)
{
    std::string text;
    text.reserve(batch.Rows.size() * 240);
    for (Row const& row : batch.Rows)
    {
        text += RowJson(row, matchJson);
        text += '\n';
    }

    return text;
}

std::string HeaderBytes(std::string const& matchId, std::string const& instance, char const* source, uint32 interval,
                        uint64 startUnixMs)
{
    std::string out;
    out.reserve(512);
    out.append("NTRC", 4);
    PutU16(out, TraceFormatVersion);
    PutU16(out, TraceFormatLittleEndian);
    PutU32(out, 0);
    PutU64(out, startUnixMs);
    PutU32(out, interval);
    PutString(out, matchId, true);
    PutString(out, instance, true);
    PutString(out, source ? source : "", true);
    PutU8(out, KindCount);
    for (uint8 id = 0; id < KindCount; ++id)
    {
        RowKind const kind = static_cast<RowKind>(id);
        std::vector<FieldDef> const& fields = KindFields(kind);
        uint32 payload = 0;
        for (FieldDef const& field : fields)
            payload += TypeBytes(field.Type);

        PutU8(out, id);
        PutString(out, KindName(kind), false);
        PutU16(out, payload);
        PutU8(out, static_cast<uint32>(fields.size()));
        for (FieldDef const& field : fields)
        {
            PutString(out, field.Name, false);
            PutU8(out, field.Type);
            PutU16(out, field.Scale);
            if (field.Type != FieldEnum)
                continue;

            PutU8(out, static_cast<uint32>(SourceNames.size()));
            for (char const* name : SourceNames)
                PutString(out, name, false);
        }
    }

    SetU32(out, HeaderSizeAt, static_cast<uint32>(out.size()));
    return out;
}

std::string BlockBytes(std::vector<Row> const& rows)
{
    std::string out;
    out.reserve(BlockHeadBytes + rows.size() * 50);
    PutU8(out, BlockRows);
    PutU32(out, rows.empty() ? 0 : Counter(rows.front().Guid));
    PutU32(out, 0);
    for (Row const& row : rows)
        PutRow(out, row);

    SetU32(out, BlockLengthAt, static_cast<uint32>(out.size() - BlockHeadBytes));
    return out;
}

std::string SafeName(std::string const& text)
{
    std::string name = text.substr(0, SafeNameLength);
    for (char& c : name)
    {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '_' && c != '-')
            c = '_';
    }

    return name.empty() ? std::string("_") : name;
}
}  // namespace NaturalTraceBuffer
