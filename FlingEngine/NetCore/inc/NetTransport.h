#pragma once

#include "Datagram.h"
#include "NetCoreAPI.h"
#include "NetEndpoint.h"

#include <chrono>
#include <span>

namespace Fling
{
    /**
     * Moves datagrams: over UDP (UdpTransport), through memory (LoopbackTransport), or over one of those with a bad
     * network in between (SimulatedTransport). Like UDP, it may lose, repeat or reorder them.
     *
     * The functions have the rules of UdpSocket. One thread uses a transport. Only Wake may be called from another.
     */
    class NETCORE_API NetTransport
    {
    public:
        virtual ~NetTransport() = default;

        /** Sends up to all datagrams, in order. Returns how many were taken. See UdpSocket::Send. */
        virtual uint32 Send(std::span<const Datagram> t_Datagrams, SocketResult& t_OutResult) = 0;

        /**
         * Fills up to all datagrams with what has arrived. Returns how many. Fewer than all means that nothing more is
         * there, or that an error stopped it: then Wait returns at once. See UdpSocket::Receive.
         */
        virtual uint32 Receive(std::span<Datagram> t_Datagrams, SocketResult& t_OutResult) = 0;

        /** Sleeps until there may be something to do, at most t_Timeout. See UdpSocket::Wait. */
        virtual bool Wait(std::chrono::nanoseconds t_Timeout) = 0;

        virtual void Wake() = 0;

        virtual NetEndpoint LocalEndpoint() const = 0;
    };
} // namespace Fling
