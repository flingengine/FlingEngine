#pragma once

#include "FlingIntegers.h"
#include "NetCoreAPI.h"
#include "NetPiece.h"
#include "NetStream.h"
#include "Strings/String.h"

#include <deque>
#include <span>
#include <unordered_map>
#include <vector>

namespace Fling
{
    enum class NetChannelMode : uint8
    {
        /** Each message arrives once, in order. A lost one holds back later ones on its channel only. */
        ReliableOrdered,
        /** Each message arrives once, as soon as it can. */
        ReliableUnordered,
        /**
         * Sent once. One that comes after a newer one is dropped. So is one that had to wait for the send budget for a
         * quarter of a second, except when a part of it is sent.
         */
        Unreliable,
    };

    struct NetMessage
    {
        uint32 Channel = 0;
        std::vector<uint8> Bytes;
    };

    /**
     * Messages on channels. A message is some bytes: make them with a NetWriter that has no name table, because a
     * message can wait behind a lost one.
     */
    class NETCORE_API MessageStream final : public NetStream
    {
    public:
        static constexpr uint32 MaxChannels = 32;

        /** Larger data uses BulkStream. */
        static constexpr uint32 MaxMessageBytes = 16 * 1024;

        /** A longer message is split, so that a small place in a packet is enough to go on. */
        static constexpr uint32 PieceBytes = 256;
        static constexpr uint32 MaxPieces = MaxMessageBytes / PieceBytes;

        /**
         * For each reliable channel, what has not arrived yet: messages, and their bytes with each piece counted in
         * full. The receiver has the same limits, so it always has a place for what is sent.
         */
        static constexpr uint32 MaxWaiting = 256;
        static constexpr uint32 MaxWaitingBytes = 256 * 1024;

        /** With more than this in messages that nobody takes, the connection ends. One Receive never brings as much. */
        static constexpr uint32 MaxUnreadBytes = 16 * 1024 * 1024;

        /**
         * For NetDriverDesc::Streams. At most MaxChannels. Both sides must have the same channels. They write in this
         * order, so put the ones that matter most first.
         */
        static NetStreamDesc Describe(String t_Name,
                                      std::vector<NetChannelMode> t_Channels,
                                      NetStreamBudget t_Budget = NetStreamBudget::Normal);

        explicit MessageStream(std::vector<NetChannelMode> t_Channels);

        /**
         * Puts a message in the queue of a channel.
         *
         * @return False, and nothing is sent, when the connection has ended, when the message is too long, or when a
         * reliable channel is full. Then
         * the other side takes less than the game sends, so try again later. A channel that stays full, with nothing of
         * it arriving for the time of NetSettings::TimeoutMs, ends the connection
         */
        [[nodiscard]] bool Send(uint32 t_Channel, std::span<const uint8> t_Bytes);

        /** Takes the next message that has arrived. Take all of them after each NetDriver::Receive, also on a side that
         * expects none: the other side can send what it wants. */
        bool Poll(NetMessage& t_Out);

        /** The reliable messages that may not have arrived yet. */
        uint32 WaitingCount(uint32 t_Channel) const;

        StreamWriteResult Write(BitWriter& t_Out, const NetWriteInfo& t_Info) override;
        bool Read(BitReader& t_In, uint64 t_Sequence) override;
        void OnDelivered(PacketId t_Packet) override;
        void OnLost(PacketId t_Packet) override;
        void OnEnded() override { m_HasEnded = true; }
        uint64 ResentBits() const override { return m_ResentBits; }

    private:
        struct OutgoingMessage
        {
            std::vector<uint8> Bytes;
            std::vector<NetPiece> Pieces;
            /** When the game sent it. */
            int64 SinceNs = 0;
            uint32 DeliveredPieces = 0;
        };

        struct IncomingMessage
        {
            /** 0: nothing of it has arrived. */
            uint32 PieceCount = 0;
            /** One bit for each piece. */
            uint64 Received = 0;
            bool IsGiven = false;
            std::vector<uint8> Bytes;

            bool IsComplete() const;
        };

        struct Channel
        {
            NetChannelMode Mode = NetChannelMode::ReliableOrdered;

            /** The first one has the id FirstId. Each has an id of its own, from 1. */
            std::deque<OutgoingMessage> Outgoing;
            uint64 FirstId = 1;
            uint32 OutgoingBytes = 0;
            /** It was full for a message, and no piece has arrived since. */
            bool IsStuck = false;
            /** For how long, without the time in which the stream was not allowed to write. */
            int64 StuckNs = 0;

            /** Reliable: the first one has the id NextId. Unreliable: only that one, which is the newest. */
            std::deque<IncomingMessage> Incoming;
            uint64 NextId = 1;
            uint32 IncomingBytes = 0;
            /** Unreliable: of the newest packet that had a piece. */
            uint64 NewestSequence = 0;
        };

        /** The oldest message of an unreliable channel that is not partly sent. False when there is none. */
        static bool DropOldest(Channel& t_Channel);

        struct SentPiece
        {
            uint32 Channel = 0;
            uint64 Id = 0;
            uint32 Piece = 0;
        };

        static uint32 PieceCount(std::size_t t_Bytes);

        /** False when it does not fit. */
        bool
        WritePiece(BitWriter& t_Out, uint32 t_Channel, uint64 t_Id, const OutgoingMessage& t_Message, uint32 t_Piece);

        bool ReadPiece(BitReader& t_In, uint64 t_Sequence);
        void ReadUnreliable(uint32 t_Channel,
                            uint16 t_Id,
                            uint32 t_Count,
                            uint32 t_Piece,
                            std::span<const uint8> t_Bytes,
                            uint64 t_Sequence);
        bool TakePiece(IncomingMessage& t_Message, uint32 t_Count, uint32 t_Piece, std::span<const uint8> t_Bytes);
        void Give(uint32 t_Channel, IncomingMessage& t_Message);

        std::vector<Channel> m_Channels;
        uint32 m_ChannelBits = 0;
        std::unordered_map<PacketId, std::vector<SentPiece>> m_Sent;
        std::deque<NetMessage> m_Arrived;
        uint64 m_ArrivedBytes = 0;
        int64 m_LastWriteNs = 0;
        /** The connection has ended, so Send takes nothing. */
        bool m_HasEnded = false;
        uint64 m_ResentBits = 0;
    };
} // namespace Fling
