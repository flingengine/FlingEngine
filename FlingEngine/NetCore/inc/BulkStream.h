#pragma once

#include "FlingIntegers.h"
#include "NetCoreAPI.h"
#include "NetPiece.h"
#include "NetStream.h"
#include "Strings/String.h"

#include <deque>
#include <unordered_map>
#include <vector>

namespace Fling
{
    /** Who may send. The other side ends the connection when it gets a payload all the same. */
    enum class BulkDirection : uint8
    {
        ToClient,
        ToServer,
        Both,
    };

    /**
     * Large payloads, such as all of the state for a player who joins late. One after the other, each arrives once and
     * whole. It uses only budget that the other streams leave.
     */
    class NETCORE_API BulkStream final : public NetStream
    {
    public:
        static constexpr uint32 DefaultMaxBytes = 16 * 1024 * 1024;
        static constexpr uint32 LargestMaxBytes = 256 * 1024 * 1024;

        /** A payload is sent in blocks of this size. */
        static constexpr uint32 BlockBytes = 512;

        /** So many blocks can be on their way. The receiver has memory for no more than these, and what came before. */
        static constexpr uint32 WindowBlocks = 1024;

        /**
         * For NetDriverDesc::Streams. Put it last.
         *
         * @param t_MaxBytes  The largest payload, at most LargestMaxBytes. Both sides must have the same. A receiver
         * can need twice as much memory for each connection
         */
        static NetStreamDesc Describe(String t_Name, BulkDirection t_Direction, uint32 t_MaxBytes = DefaultMaxBytes);

        explicit BulkStream(uint32 t_MaxBytes = DefaultMaxBytes, bool t_MaySend = true, bool t_MayReceive = true);

        /** Puts a payload in the queue. False when it is too large, or when this side may not send. */
        [[nodiscard]] bool Send(std::vector<uint8> t_Bytes);

        /**
         * Takes the next payload that has arrived. Take all of them after each NetDriver::Receive. With more bytes
         * waiting than the largest payload has, and 512 KiB, the connection ends.
         */
        bool Poll(std::vector<uint8>& t_Out);

        /** The payloads that have not arrived in full. */
        uint32 WaitingCount() const { return static_cast<uint32>(m_Outgoing.size()); }

        /** Of the payload that arrives now: the bytes that are here with no gap, and the full size. 0 of 0 for none. */
        uint32 ReceivedBytes() const;
        uint32 ExpectedBytes() const { return m_HasIncoming ? m_IncomingSize : 0; }

        StreamWriteResult Write(BitWriter& t_Out, const NetWriteInfo& t_Info) override;
        bool Read(BitReader& t_In, uint64 t_Sequence) override;
        void OnDelivered(PacketId t_Packet) override;
        void OnLost(PacketId t_Packet) override;
        void OnEnded() override { m_HasEnded = true; }
        uint64 ResentBits() const override { return m_ResentBits; }

    private:
        struct SentBlock
        {
            uint64 Payload = 0;
            uint32 Block = 0;
        };

        static uint32 BlockCount(uint32 t_Bytes);
        /** The size of one block. Only the last one is shorter. */
        static uint32 BlockSize(uint32 t_Bytes, uint32 t_Block);

        NetPiece* FindPiece(const SentBlock& t_Sent);

        const uint32 m_MaxBytes;
        const bool m_MaySend;
        const bool m_MayReceive;
        uint32 m_SizeBits = 0;

        /** The first one is on its way, and has the number m_OutgoingId. */
        std::deque<std::vector<uint8>> m_Outgoing;
        uint64 m_OutgoingId = 1;
        /** From the first block that has not arrived. */
        std::deque<NetPiece> m_Window;
        uint32 m_WindowStart = 0;
        std::unordered_map<PacketId, std::vector<SentBlock>> m_Sent;

        /** The payload that arrives now. */
        uint64 m_IncomingId = 1;
        bool m_HasIncoming = false;
        uint32 m_IncomingSize = 0;
        /** All blocks before this one are here. */
        uint32 m_IncomingStart = 0;
        /** One for each block from m_IncomingStart. */
        std::deque<bool> m_Received;
        std::vector<uint8> m_IncomingBytes;
        std::deque<std::vector<uint8>> m_Arrived;
        uint64 m_ArrivedBytes = 0;
        /** The connection has ended, so Send takes nothing. */
        bool m_HasEnded = false;
        uint64 m_ResentBits = 0;
    };
} // namespace Fling
