#pragma once

#include "BitWriter.h"
#include "FlingIntegers.h"
#include "NetCoreAPI.h"

#include <concepts>
#include <optional>
#include <span>
#include <type_traits>

namespace Fling
{
    /** Builds with another number cannot talk to each other. */
    inline constexpr uint32 NetProtocolVersion = 2;

    /** The largest UDP payload that is sent. It fits every IPv6 network, and nearly every IPv4 one. */
    inline constexpr uint32 MaxPacketBytes = 1200;

    /** Not used at the end of each packet, for the tag of a later encryption. */
    inline constexpr uint32 ReservedPacketBytes = 16;

    inline constexpr uint32 PacketHeaderBytes = 27;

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

        /**
         * The low bits of the full number. See ExpandSequence. 16 bits are not enough: with no timeout, one side can
         * stand in a debugger while the other one sends more packets than those can tell apart.
         */
        uint32 Sequence = 0;

        /** The newest sequence that was received, and one bit for each of the 64 before it. */
        uint32 Ack = 0;
        uint64 AckBits = 0;

        /** How long the packet Ack was held before this one was sent, in steps of 10 us. */
        uint16 AckDelay = 0;

        NETCORE_API void Write(BitWriter& t_Out) const;

        /** Nothing when the packet is too short, too long, or not one of a connection. */
        NETCORE_API static std::optional<NetPacketHeader> Read(std::span<const uint8> t_Packet);
    };

    /**
     * The full number that is nearest to t_Near and has these low bits: 32 for a packet, 16 for a message. 0, which
     * none of them has, when there is none.
     */
    template <std::unsigned_integral T>
    constexpr uint64 ExpandSequence(const T t_Wire, const uint64 t_Near)
    {
        const auto Difference = static_cast<std::make_signed_t<T>>(static_cast<T>(t_Wire - static_cast<T>(t_Near)));
        const int64 Full = static_cast<int64>(t_Near) + Difference;
        return Full > 0 ? static_cast<uint64>(Full) : 0;
    }
} // namespace Fling
