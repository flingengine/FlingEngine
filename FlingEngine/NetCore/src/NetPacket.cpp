#include "BitReader.h"
#include "NetPacket.h"

namespace Fling
{
    void NetPacketHeader::Write(BitWriter& t_Out) const
    {
        t_Out.Bits(static_cast<uint8>(Type), 8);
        t_Out.Bits(ConnectionId, 64);
        t_Out.Bits(Sequence, 16);
        t_Out.Bits(Ack, 16);
        t_Out.Bits(AckBits, 64);
        t_Out.Bits(AckDelay, 16);
    }

    std::optional<NetPacketHeader> NetPacketHeader::Read(const std::span<const uint8> t_Packet)
    {
        if (t_Packet.size() < PacketHeaderBytes || t_Packet.size() > MaxPacketBytes)
        {
            return std::nullopt;
        }
        BitReader In(t_Packet);
        const uint64 Type = In.Bits(8);
        if (Type < static_cast<uint8>(NetPacketType::Payload) || Type > static_cast<uint8>(NetPacketType::Disconnect))
        {
            return std::nullopt;
        }
        NetPacketHeader Result;
        Result.Type = static_cast<NetPacketType>(Type);
        Result.ConnectionId = In.Bits(64);
        Result.Sequence = static_cast<uint16>(In.Bits(16));
        Result.Ack = static_cast<uint16>(In.Bits(16));
        Result.AckBits = In.Bits(64);
        Result.AckDelay = static_cast<uint16>(In.Bits(16));
        return Result;
    }
} // namespace Fling
