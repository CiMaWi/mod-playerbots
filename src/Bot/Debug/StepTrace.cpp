/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "StepTrace.h"

#include <cmath>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <ostream>
#include <sstream>
#include <string>
#include <vector>

#include "BotTravel.h"
#include "Chat.h"
#include "Map.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "ObjectAccessor.h"
#include "Opcodes.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "RpgNavMeshSnap.h"
#include "SceneFormat.h"
#include "StringFormat.h"
#include "TravelLegRules.h"
#include "WorldLog.h"
#include "WorldLogWriter.h"
#include "WorldPacket.h"

std::atomic<bool> StepTrace::any{false};

namespace
{
constexpr size_t PIECE_BYTES = 1024 * 1024;
constexpr float NO_HEIGHT = -90000.0f;  // under every INVALID_HEIGHT of the map and the vmaps
constexpr float MESH_ACROSS_YARDS = 1.0f;
constexpr float MESH_VERTICAL_YARDS = 10.0f;
constexpr uint8 MONSTER_MOVE_STOP = 1;  // MonsterMoveType (MovementPacketBuilder.cpp)
constexpr uint8 MONSTER_MOVE_SPOT = 2;
constexpr uint8 MONSTER_MOVE_TARGET = 3;
constexpr uint8 MONSTER_MOVE_ANGLE = 4;
constexpr float PACKED_YARDS = 0.25f;  // ByteBuffer::appendPackXYZ
constexpr char const* USAGE = "WATCH: steps: use playerbots watch steps <bot> on|off, or steps off for all";

struct Trace
{
    std::string name;
    std::string text;
    uint32 pieces = 0;
    uint32 steps = 0;
    uint32 moves = 0;
    uint32 splineId = 0;
    std::string lastStep;  // the last step without its time
};

std::mutex tracesLock;
std::map<uint64, Trace> traces;  // by the bot's raw guid

std::string PlaceText(float x, float y, float z) { return Acore::StringFormat("[{:.3f},{:.3f},{:.3f}]", x, y, z); }

std::string PlaceText(G3D::Vector3 const& point) { return PlaceText(point.x, point.y, point.z); }

std::string HeightText(float z) { return z > NO_HEIGHT ? Acore::StringFormat("{:.3f}", z) : std::string("null"); }

// The trace's text handed to the writer thread as its next file; false when the world log does not run
bool WritePiece(Trace& trace)
{
    if (trace.text.empty())
        return true;

    // WorldLog::Dir() is <store>/<instance>/raw/<session>, as Scene.cpp reads it
    std::filesystem::path session(WorldLog::Dir());
    if (!session.has_filename())
        session = session.parent_path();
    std::filesystem::path const store = session.parent_path().parent_path().parent_path();
    std::string const label = Acore::StringFormat("steps-{}", ++trace.pieces);
    std::filesystem::path const file =
        store / "scenes" / session.filename() / SceneFormat::FileName(WorldLog::NowMs(), trace.name, label);

    auto const text = std::make_shared<std::string const>(std::move(trace.text));
    trace.text.clear();
    return WorldLogWriter::Instance().EnqueueFile(file.string(),
                                                  [text](std::ostream& out)
                                                  {
                                                      out.write(text->data(),
                                                                static_cast<std::streamsize>(text->size()));
                                                      out.flush();
                                                      return static_cast<bool>(out);
                                                  });
}

void AddLine(Trace& trace, std::string const& line)
{
    trace.text += line;
    trace.text.push_back('\n');
    if (trace.text.size() >= PIECE_BYTES)
        WritePiece(trace);
}

// Reads a packet from the front; a read past its end gives 0 and marks the packet as cut
class PacketReader
{
public:
    explicit PacketReader(WorldPacket const& from) : packet(from) {}

    template <class T>
    T Read()
    {
        if (at + sizeof(T) > packet.size())
        {
            cut = true;
            return T{};
        }
        T const value = packet.read<T>(at);
        at += sizeof(T);
        return value;
    }

    uint64 ReadPackedGuid()
    {
        uint8 const mask = Read<uint8>();
        uint64 raw = 0;
        for (uint32 i = 0; i < 8; ++i)
            if (mask & (1 << i))
                raw |= uint64(Read<uint8>()) << (i * 8);
        return raw;
    }

    G3D::Vector3 ReadPoint()
    {
        float const x = Read<float>();
        float const y = Read<float>();
        float const z = Read<float>();
        return {x, y, z};
    }

    bool Cut() const { return cut; }

private:
    WorldPacket const& packet;
    size_t at = 0;
    bool cut = false;
};

// The low `bits` of a packed offset, with its sign
float Unpacked(uint32 value, uint32 bits)
{
    int32 const low = static_cast<int32>(value & ((1u << bits) - 1));
    return static_cast<float>(low >= (1 << (bits - 1)) ? low - (1 << bits) : low) * PACKED_YARDS;
}

// SMSG_MONSTER_MOVE after the guid, as the client reads it (PacketBuilder::WriteMonsterMove)
std::string MonsterMoveText(PacketReader& in)
{
    in.Read<uint8>();  // a voluntary vehicle exit
    G3D::Vector3 const start = in.ReadPoint();
    uint32 const spline = in.Read<uint32>();
    uint8 const type = in.Read<uint8>();
    std::string text =
        Acore::StringFormat(",\"spline\":{},\"type\":{},\"start\":{}", spline, uint32(type), PlaceText(start));
    if (type == MONSTER_MOVE_STOP)
        return text;

    if (type == MONSTER_MOVE_SPOT)
        in.ReadPoint();
    else if (type == MONSTER_MOVE_TARGET)
        in.Read<uint64>();
    else if (type == MONSTER_MOVE_ANGLE)
        in.Read<float>();

    Movement::MoveSplineFlag const flags(in.Read<uint32>());
    if (flags.hasFlag(Movement::MoveSplineFlag::Animation))
    {
        in.Read<uint8>();
        in.Read<uint32>();
    }
    uint32 const duration = in.Read<uint32>();
    if (flags.hasFlag(Movement::MoveSplineFlag::Parabolic))
    {
        in.Read<float>();
        in.Read<uint32>();
    }
    uint32 const count = in.Read<uint32>();
    text += Acore::StringFormat(",\"flags\":{},\"ms\":{},\"count\":{}", flags.raw(), duration, count);

    std::vector<G3D::Vector3> points;
    if (flags.isSmooth())
        for (uint32 i = 0; i < count && !in.Cut(); ++i)
            points.push_back(in.ReadPoint());
    else
    {
        // The destination, then each point between as its packed offset from the middle of start and destination
        G3D::Vector3 const last = in.ReadPoint();
        G3D::Vector3 const middle = (start + last) / 2.0f;
        for (uint32 i = 1; i < count && !in.Cut(); ++i)
        {
            uint32 const packed = in.Read<uint32>();
            points.push_back(
                middle - G3D::Vector3(Unpacked(packed, 11), Unpacked(packed >> 11, 11), Unpacked(packed >> 22, 10)));
        }
        points.push_back(last);
    }

    text += ",\"points\":[";
    for (size_t i = 0; i < points.size(); ++i)
        text += (i ? "," : "") + PlaceText(points[i]);
    return text + "]";
}

// The trip's last act and its target (TravelLegTypes.h), or empty
std::string TripText(PlayerbotAI* botAI)
{
    auto const* const data = botAI->GetTravel().Trip();
    if (!data)
        return {};
    TravelLegs::Trip const& trip = data->trip;
    return Acore::StringFormat(",\"act\":\"{}\",\"target\":{}", TravelLegs::ActWord(trip.lastAct),
                               PlaceText(trip.lastTarget.x, trip.lastTarget.y, trip.lastTarget.z));
}

// The piece of the spline under way (a finished or empty spline has none), or empty
std::string PieceText(Movement::MoveSpline const& spline)
{
    if (!spline.Initialized() || spline.Finalized())
        return {};
    int32 const at = spline._currentSplineIdx();
    return Acore::StringFormat(",\"piece\":{},\"pieces\":{},\"from\":{},\"to\":{}", at - spline._Spline().first(),
                               spline._Spline().last() - spline._Spline().first(),
                               PlaceText(spline._Spline().getPoint(at)), PlaceText(spline._Spline().getPoint(at + 1)));
}
}  // namespace

void StepTrace::Sample(PlayerbotAI* botAI, Player* bot)
{
    if (!bot->IsInWorld())
        return;

    std::lock_guard<std::mutex> guard(tracesLock);
    auto const found = traces.find(bot->GetGUID().GetRawValue());
    if (found == traces.end())
        return;
    Trace& trace = found->second;

    float const x = bot->GetPositionX();
    float const y = bot->GetPositionY();
    float const z = bot->GetPositionZ();
    float meshX = x;
    float meshY = y;
    float meshZ = z;
    std::string mesh = "null";
    if (NavMeshSnap::Nearest(bot->GetMap(), meshX, meshY, meshZ, MESH_ACROSS_YARDS, MESH_VERTICAL_YARDS) ==
        NavMeshSnap::Result::Found)
        mesh = Acore::StringFormat("{:.3f},\"off\":{:.3f}", meshZ, std::hypot(meshX - x, meshY - y));

    Movement::MoveSpline const& spline = *bot->movespline;
    uint32 const splineId = spline.Initialized() ? spline.GetId() : 0;
    std::string step = Acore::StringFormat(
        "\"at\":{},\"spline\":{},\"new\":{}{},\"grid\":{},\"ground\":{},\"mesh\":{},\"flags\":{},\"gen\":{}{}}}",
        PlaceText(x, y, z), splineId, splineId != trace.splineId, PieceText(spline),
        HeightText(bot->GetMap()->GetGridHeight(x, y)), HeightText(bot->GetMapHeight(x, y, z)), mesh,
        bot->m_movementInfo.GetMovementFlags(), uint32(bot->GetMotionMaster()->GetCurrentMovementGeneratorType()),
        TripText(botAI));
    trace.splineId = splineId;
    // A bot that stands still repeats itself at every update
    if (step == trace.lastStep)
        return;
    ++trace.steps;
    AddLine(trace, Acore::StringFormat("{{\"k\":\"step\",\"t\":{},{}", WorldLog::NowMs(), step));
    trace.lastStep = std::move(step);
}

void StepTrace::OnPacket(Player* receiver, bool receiverIsBot, WorldPacket const& packet)
{
    PacketReader in(packet);
    uint64 const mover = in.ReadPackedGuid();
    bool const own = receiver->GetGUID().GetRawValue() == mover;
    // The other bots around are sent the same packets
    if (in.Cut() || !mover || (receiverIsBot && !own))
        return;

    std::lock_guard<std::mutex> guard(tracesLock);
    auto const found = traces.find(mover);
    if (found == traces.end())
        return;

    uint16 const opcode = packet.GetOpcode();
    std::string const name = GetOpcodeNameForLogging(static_cast<Opcodes>(opcode));
    if (name.find("MOVE") == std::string::npos && name.find("SPLINE") == std::string::npos)
        return;

    std::string text;
    if (opcode == SMSG_MONSTER_MOVE)
        text = MonsterMoveText(in);
    else if (name.find("MSG_MOVE_") != std::string::npos && name.find("SMSG_") == std::string::npos &&
             opcode != MSG_MOVE_TELEPORT_ACK)
    {
        uint32 const flags = in.Read<uint32>();
        in.Read<uint16>();
        in.Read<uint32>();
        text = Acore::StringFormat(",\"flags\":{},\"start\":{}", flags, PlaceText(in.ReadPoint()));
    }

    ++found->second.moves;
    AddLine(found->second,
            Acore::StringFormat("{{\"k\":\"move\",\"t\":{},\"for\":\"{}\",\"op\":\"{}\",\"bytes\":{},\"cut\":{}{}}}",
                                WorldLog::NowMs(), own ? "self" : receiver->GetName(), name, packet.size(), in.Cut(),
                                text));
}

bool StepTrace::HandleCommand(ChatHandler* handler, char const* args)
{
    std::istringstream words(args ? args : "");
    std::string who;
    std::string verb;
    words >> who >> verb;

    bool const all = who == "off" && verb.empty();
    if (!all && verb != "on" && verb != "off")
    {
        handler->SendSysMessage(USAGE);
        return true;
    }
    if (!all && !normalizePlayerName(who))
    {
        handler->PSendSysMessage("WATCH: steps: no bot {}", who);
        return true;
    }

    if (verb == "on")
    {
        Player* const bot = ObjectAccessor::FindPlayerByName(who);
        if (!WorldLog::Active())
            handler->SendSysMessage("WATCH: steps: the world log is off, nothing would be written");
        else if (!bot || !GET_PLAYERBOT_AI(bot))
            handler->PSendSysMessage("WATCH: steps: no bot {} in the world", who);
        else
        {
            std::lock_guard<std::mutex> guard(tracesLock);
            traces.try_emplace(bot->GetGUID().GetRawValue()).first->second.name = bot->GetName();
            any.store(true, std::memory_order_relaxed);
            handler->PSendSysMessage("WATCH: steps {}: on, {} bots traced", bot->GetName(), traces.size());
        }
        return true;
    }

    std::lock_guard<std::mutex> guard(tracesLock);
    size_t ended = 0;
    for (auto it = traces.begin(); it != traces.end();)
    {
        Trace& trace = it->second;
        if (!all && trace.name != who)
        {
            ++it;
            continue;
        }
        bool const written = WritePiece(trace);
        handler->PSendSysMessage("WATCH: steps {}: off, {} steps, {} moves in {} files{}", trace.name, trace.steps,
                                 trace.moves, trace.pieces, written ? "" : ", the last not written");
        it = traces.erase(it);
        ++ended;
    }
    any.store(!traces.empty(), std::memory_order_relaxed);
    if (!ended)
        handler->SendSysMessage("WATCH: steps: nothing traced");
    return true;
}
