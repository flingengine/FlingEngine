#pragma once

#include "FlingTypes.h"

/**
 * What a profile capture can record of the network: each packet, and what each stream put in it. Off by default,
 * because it is many events. Profiler::SetRecordNetwork and --profile-net turn it on. NetCore records it, and FlingProf
 * reads it.
 */
#if WITH_PROFILER

namespace Fling
{
    /** Do not change the numbers: they are in the files. */
    enum class ProfileNetKind : uint8
    {
        /** A datagram left. Name: its type. Size: its bytes. Packet: the number of a packet that streams filled, or 0.
         */
        Sent = 0,
        /** A datagram arrived. Name: its type. Size: its bytes. Packet: its sequence, or 0. */
        Received = 1,
        /** The datagram of the Received before it on this thread was not used. Name: why. Size: its bytes. */
        Refused = 2,
        /** An ack came for the packet with this number, or for a heartbeat (0). */
        Delivered = 3,
        /** It is known that no ack will come. Packet as for Delivered. */
        Lost = 4,
        /** One measured round trip, without the time that the ack waited at the other side. Extra: nanoseconds. */
        RoundTrip = 5,
        /** A stream wrote into a packet. Name: the stream. Size: bits. Extra: how many of them were sent before. */
        StreamWritten = 6,
        /** The game read the part of a stream. Name: the stream. Size: bits. Packet: the sequence, as in Received. */
        StreamRead = 7,
        /**
         * How a connection does, some times per second. Name: "Incoming" for one that this side accepted, or
         * "Outgoing". Extra: the smoothed ping, and Packet: the jitter, in nanoseconds. Size: the send budget in bytes
         * per second.
         */
        State = 8,
        /** A connection ended, also one that was never open. Name: why. Packet: how many packets had no ack yet. */
        Ended = 9,
    };

    /** The addresses of the players are not in it, because people give captures to others. */
    struct ProfileNetEvent
    {
        /** PlatformTime::SteadyNanoseconds. In a loaded capture: from its start. */
        int64 TimeNs = 0;
        uint64 Packet = 0;
        uint64 Extra = 0;
        uint32 Size = 0;
        /** Which connection: a number from 1 that is used once in a run. 0: none yet, as in a handshake. */
        uint32 Link = 0;
        /** From ProfilerBackend::RegisterName. In a loaded capture: an index into ProfileCapture::Names. */
        uint32 Name = 0;
        ProfileNetKind Kind = ProfileNetKind::Sent;
    };
} // namespace Fling

#endif // WITH_PROFILER
