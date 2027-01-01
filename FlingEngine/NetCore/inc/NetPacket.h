#pragma once

#include "BitWriter.h"
#include "FlingIntegers.h"
#include "NetCoreAPI.h"

#include <optional>
#include <span>

namespace Fling
{
    /** Builds with another number cannot talk to each other. */
    inline constexpr uint32 NetProtocolVersion = 1;

    /** The largest UDP payload that is sent. It fits every IPv6 network, and nearly every IPv4 one. */
    inline constexpr uint32 MaxPacketBytes = 1200;

    /** Not used at the end of each packet, for the tag of a later encryption. */
    inline constexpr uint32 ReservedPacketBytes = 16;

    inline constexpr uint32 PacketHeaderBytes = 23;

    /** What is left for the sections of the streams. */
    inline constexpr uint32 MaxPacketDataBytes = MaxPacketBytes - ReservedPacketBytes - PacketHeaderBytes;

    enum class NetPacketType : uint8
    {
        ConnectRequest = 1,
        Challenge,
        ChallengeResponse,
        Accepted,
        Denied,
        /** From here on, the packets of a connection. They have a NetPacketHeader. */
        Payload,
        Heartbeat,
        Disconnect,
    };

    /** The start of each packet of a connection. */
    struct NetPacketHeader
    {
        /** For AckDelay: at least this long, so it gives no ping. */
        static constexpr uint16 MaxAckDelay = 0xFFFF;

        NetPacketType Type = NetPacketType::Heartbeat;
        uint64 ConnectionId = 0;

        /** The low bits of the full number. See ExpandSequence. */
        uint16 Sequence = 0;

        /** The newest sequence that was received, and one bit for each of the 64 before it. */
        uint16 Ack = 0;
        uint64 AckBits = 0;

        /** How long the packet Ack was held before this one was sent, in steps of 10 us. */
        uint16 AckDelay = 0;

        NETCORE_API void Write(BitWriter& t_Out) const;

        /** Nothing when the packet is too short, too long, or not one of a connection. */
        NETCORE_API static std::optional<NetPacketHeader> Read(std::span<const uint8> t_Packet);
    };

    /** The full number that is nearest to t_Near and has these low 16 bits. 0, which no packet has, when there is none.
     */
    constexpr uint64 ExpandSequence(const uint16 t_Wire, const uint64 t_Near)
    {
        const int16 Difference = static_cast<int16>(static_cast<uint16>(t_Wire - static_cast<uint16>(t_Near)));
        const int64 Full = static_cast<int64>(t_Near) + Difference;
        return Full > 0 ? static_cast<uint64>(Full) : 0;
    }
} // namespace Fling
