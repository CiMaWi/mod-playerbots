/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PETITIONPACKETS_H
#define _PLAYERBOT_PETITIONPACKETS_H

#include <string>

#include "Define.h"
#include "ObjectGuid.h"
#include "Opcodes.h"
#include "WorldPacket.h"

// The client's packets of a guild charter's life, as the core's handlers read them (PetitionsHandler.cpp). The
// handlers change petitions that several bots share: world thread only
namespace PetitionPackets
{
inline WorldPacket Buy(ObjectGuid master, std::string const& guildName)
{
    WorldPacket packet(CMSG_PETITION_BUY);
    packet << master;
    packet << uint32(0);
    packet << uint64(0);
    packet << guildName;
    packet << std::string();
    for (uint8 i = 0; i < 7; ++i)
        packet << uint32(0);
    packet << uint16(0);
    for (uint8 i = 0; i < 3; ++i)
        packet << uint32(0);
    for (uint8 i = 0; i < 10; ++i)
        packet << std::string();
    packet << uint32(0);  // index
    packet << uint32(0);
    return packet;
}

inline WorldPacket Offer(ObjectGuid charter, ObjectGuid player)
{
    WorldPacket packet(CMSG_OFFER_PETITION);
    packet << uint32(0);
    packet << charter;
    packet << player;
    return packet;
}

inline WorldPacket Sign(ObjectGuid charter)
{
    WorldPacket packet(CMSG_PETITION_SIGN);
    packet << charter;
    packet << uint8(0);
    return packet;
}

inline WorldPacket Decline(ObjectGuid charter)
{
    WorldPacket packet(MSG_PETITION_DECLINE);
    packet << charter;
    return packet;
}

inline WorldPacket TurnIn(ObjectGuid charter)
{
    WorldPacket packet(CMSG_TURN_IN_PETITION);
    packet << charter;
    return packet;
}
}  // namespace PetitionPackets

#endif
