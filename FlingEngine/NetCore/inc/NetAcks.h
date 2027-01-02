#pragma once

#include "FlingIntegers.h"
#include "NetCoreAPI.h"
#include "NetPacket.h"

#include <array>
#include <cstddef>
#include <deque>
#include <optional>
#include <vector>

namespace Fling
{
    /**
     * A packet as the streams know it: a count of the packets that were filled on one connection, from 1. The sequence
     * on the wire is another number, because heartbeats have one too. 0 is no packet.
     */
    using PacketId = uint64;

    /** Which packets of the other side have arrived. It makes the acks, and refuses a packet that comes twice. */
    class NETCORE_API NetReceiveWindow
    {
    public:
        /**
         * A packet that is this much older than the newest one is refused. It must be more than the 65 that an ack
         * names. It must also be at most 32768 / MessageStream::MaxWaiting: each packet can bring that many new
         * messages, and the 16 bits of their ids tell only 32768 apart. An older packet could bring back an id that
         * means a new message.
         */
        static constexpr uint32 Size = 128;

        /** After this many packets, an ack must go out, so that none leaves the 64 bits before it was acked. */
        static constexpr uint32 MaxUnacked = 16;

        /** The full number of a packet, or nothing when it is too old or was received before. */
        std::optional<uint64> Check(uint32 t_Wire) const;

        /** Now it will be acked. Call it only when nothing can lose the packet any more. */
        void Record(uint64 t_Sequence, int64 t_NowNs);

        /** Writes Ack, AckBits and AckDelay. */
        void FillAcks(NetPacketHeader& t_Out, int64 t_NowNs) const;

        /** A packet with the acks has left. */
        void OnAcksSent() { m_Unacked = 0; }

        /** The highest sequence so far. 0 until the first. */
        uint64 Newest() const { return m_Newest; }

        bool MustAckNow() const { return m_Unacked >= MaxUnacked; }

    private:
        bool Has(uint64 t_Sequence) const;

        /** One bit for each of the last packets, at the sequence modulo Size. */
        std::array<uint64, Size / 64> m_Bits{};
        /** The AckBits: bit 0 is the packet before the newest one. */
        uint64 m_Recent = 0;
        uint64 m_Newest = 0;
        int64 m_NewestNs = 0;
        uint32 m_Unacked = 0;
    };

    /**
     * The packets that this side sent, until it knows what became of them.
     *
     * A packet is lost when three newer ones have arrived. That is a guess: it can still arrive later. Each packet is
     * reported exactly once, as delivered or as lost, so an ack after the loss is ignored.
     */
    class NETCORE_API NetSendWindow
    {
    public:
        static constexpr uint32 NewerAcksForLoss = 3;

        /** So many packets can be on the way. More would only be possible with a very bad or a hostile other side. */
        static constexpr std::size_t MaxPending = 2048;

        struct Result
        {
            /** Without the packets that have no PacketId. */
            std::vector<PacketId> Delivered;
            std::vector<PacketId> Lost;

            /** With all packets. */
            uint32 DeliveredCount = 0;
            uint32 LostCount = 0;
            std::size_t DeliveredBytes = 0;

            /** The round trip time, when this ack gives one. */
            std::optional<int64> RoundTripNs;

            void Clear();
        };

        bool IsFull() const { return m_Packets.size() >= MaxPending; }

        /** The packets that have no ack yet, and are not lost. */
        uint32 PendingCount() const;

        /** Gives up the oldest ones when it is full, so that Add can go on, and a connection never stops for good. */
        void MakeRoom(Result& t_Out);

        /** What the next Add returns, for the header of a packet that may not leave yet. */
        uint64 NextSequence() const { return m_FirstSequence + m_Packets.size(); }

        /** Gives the next sequence to a packet that is sent now. t_Id is 0 for one that no stream filled. */
        uint64 Add(PacketId t_Id, std::size_t t_Bytes, int64 t_NowNs);

        /**
         * Reads the acks of a packet. Adds to t_Out.
         *
         * @return False, and nothing changed, for an ack of a packet that was never sent
         */
        bool ReadAcks(const NetPacketHeader& t_Header, int64 t_NowNs, Result& t_Out);

        /** Reports all that is left as lost, when the connection ends. */
        void LoseAll(Result& t_Out);

    private:
        enum class State : uint8
        {
            Pending,
            Delivered,
            Lost,
        };

        struct Packet
        {
            PacketId Id = 0;
            std::size_t Bytes = 0;
            int64 SentNs = 0;
            State Now = State::Pending;
        };

        Packet* Find(uint64 t_Sequence);
        void Deliver(Packet& t_Packet, Result& t_Out);
        static void Lose(Packet& t_Packet, Result& t_Out);

        /** The first one has the sequence m_FirstSequence, and the others follow with no gap. */
        std::deque<Packet> m_Packets;
        uint64 m_FirstSequence = 1;
    };

    /** The smoothed round trip time. */
    class NETCORE_API NetPing
    {
    public:
        void Add(int64 t_SampleNs, int64 t_NowNs);

        /** 0 until the first sample. */
        int64 PingNs() const { return m_PingNs; }
        int64 JitterNs() const { return m_JitterNs; }

        /** The lowest sample of the last 10 to 15 s. 0 until the first. */
        int64 LowestNs() const;

        bool HasSample() const { return m_HasSample; }

    private:
        int64 m_PingNs = 0;
        int64 m_JitterNs = 0;
        int64 m_LastSampleNs = 0;
        /** Of the 5 s part that runs now, and of the two before it. */
        std::array<int64, 3> m_LowestNs{};
        int64 m_PartStartNs = 0;
        bool m_HasSample = false;
    };
} // namespace Fling
