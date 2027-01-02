#pragma once

#include "BitReader.h"
#include "BitWriter.h"
#include "FlingIntegers.h"
#include "NetAcks.h"
#include "NetCoreAPI.h"
#include "Strings/String.h"

#include <functional>
#include <memory>

namespace Fling
{
    enum class StreamWriteResult : uint8
    {
        /** Nothing written. The other side does not hear of this stream. */
        NoData,
        /** Wrote all that it wants to in this packet. */
        Done,
        /** Has more, for the next packet if the budget allows one. Also when nothing fitted into this one. */
        HasMore,
        /** The stream cannot go on, because the other side takes nothing. The connection ends with TimedOut. */
        Failed,
    };

    struct NetWriteInfo
    {
        PacketId Packet = 0;
        int64 NowNs = 0;

        /** The time since the NetDriver::Send before this one: long after a hitch. */
        int64 StepNs = 0;

        /** The smoothed round trip. 0 when it is not known yet. */
        int64 PingNs = 0;

        /** The time between two heartbeats, which is also how long an ack can wait at the other side. */
        int64 HeartbeatNs = 100'000'000;

        /** NetSettings::TimeoutMs: when to return Failed. 0: never. */
        int64 TimeoutNs = 0;
    };

    /**
     * One kind of data on one connection. It writes its own part of each packet, keeps a record of what it wrote, and
     * hears later what became of the packet. So each kind has its own meaning of "reliable".
     *
     * A "lost" packet may still have arrived, or arrive later. So a stream must accept the same data twice.
     *
     * All calls are on the tick thread. They must not call the NetDriver, but may call NetConnection::Disconnect.
     */
    class NETCORE_API NetStream
    {
    public:
        virtual ~NetStream() = default;

        /**
         * Writes into t_Out, which is empty and has the space that is left in the packet. Remember under t_Info.Packet
         * what was written. A writer that has an error at the end is a bug of the stream: nothing is sent, and OnLost
         * comes at once.
         */
        virtual StreamWriteResult Write(BitWriter& t_Out, const NetWriteInfo& t_Info) = 0;

        /**
         * Reads all of what one Write of the other side made.
         *
         * @param t_Sequence  A newer packet has a higher number. They can come in any order, but each only once
         * @return False when the data is bad. An error of t_In, or bits that are left, are bad too. The connection
         *         then ends with BadData
         */
        virtual bool Read(BitReader& t_In, uint64 t_Sequence) = 0;

        /**
         * Exactly one of these comes for each packet that Write put data in, as soon as it is known, or when the
         * connection ends. They do not come in the order of the packets.
         *
         * A delivered packet is in the queue of the other game. It is read before any later packet, except when the
         * connection ends first.
         */
        virtual void OnDelivered(PacketId t_Packet) = 0;
        virtual void OnLost(PacketId t_Packet) = 0;

        /** How many bits Write wrote again since the start, because it was not known that they arrived. For NetStats.
         */
        virtual uint64 ResentBits() const { return 0; }

        /** The connection has ended, and each packet has its report. Nothing is sent or read any more. */
        virtual void OnEnded() {}
    };

    /** Which streams may write when the send budget is small. */
    enum class NetStreamBudget : uint8
    {
        /** One packet in each NetDriver::Send, also without budget. For small data that must go, such as commands. */
        Always,
        Normal,
        /** Only while half of the saved budget is left, so that it takes nothing from the others. */
        Spare,
    };

    /** One stream of a NetDriver. Each of its connections gets its own. */
    struct NetStreamDesc
    {
        /** Both sides must have the same names in the same order. */
        String Name;

        /** Anything else that both sides must have the same, as a hash. */
        uint64 Schema = 0;

        NetStreamBudget Budget = NetStreamBudget::Normal;

        /** t_IsIncoming: on the side that accepted the connection, which is the server. It must give a stream. */
        std::function<std::unique_ptr<NetStream>(bool t_IsIncoming)> Create;
    };
} // namespace Fling
