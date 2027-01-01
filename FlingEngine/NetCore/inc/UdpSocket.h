#pragma once

#include "Datagram.h"
#include "FlingIntegers.h"
#include "NetCoreAPI.h"
#include "NetEndpoint.h"
#include "Strings/String.h"

#include <chrono>
#include <memory>
#include <optional>
#include <span>

namespace Fling
{
    struct UdpSocketDesc
    {
        /**
         * Where to listen. The default is every address of the machine and a port that the OS picks. With
         * IpAddress::Any the socket serves IPv4 and IPv6, or only IPv4 on a machine with no IPv6.
         */
        NetEndpoint Local;

        /** The buffers of the OS. It may give less. A server gets the packets of all players in one buffer. */
        uint32 SendBufferBytes = 1024 * 1024;
        uint32 ReceiveBufferBytes = 1024 * 1024;
    };

    /**
     * A UDP socket that never blocks, except in Wait. Move only. The destructor closes it.
     *
     * One thread uses it. Only Wake may be called from another thread, while the socket is open and is
     * not moved.
     */
    class NETCORE_API UdpSocket
    {
    public:
        static std::optional<UdpSocket> Open(const UdpSocketDesc& t_Desc, String& t_OutError);

        ~UdpSocket();
        UdpSocket(UdpSocket&& t_Other) noexcept;
        UdpSocket& operator=(UdpSocket&& t_Other) noexcept;
        UdpSocket(const UdpSocket&) = delete;
        UdpSocket& operator=(const UdpSocket&) = delete;

        /**
         * Sends up to all datagrams, in order, and stops at the first that fails.
         *
         * @param t_OutResult  Ok when the OS took all of them, else why it did not take the next one. After TooBig,
         *                     Unreachable or Failed, the caller can skip that one and send the rest.
         * @return How many the OS took
         */
        uint32 Send(std::span<const Datagram> t_Datagrams, SocketResult& t_OutResult);

        /**
         * Fills up to all datagrams with what has arrived. Bytes is the buffer to fill, and then the part that was
         * filled, so set it again before the next call. A datagram that does not fit in its buffer comes back with no
         * bytes, never cut short. An empty datagram looks the same: neither is of use to a protocol.
         *
         * @param t_OutResult  Ok when at least one arrived, else WouldBlock or an error
         * @return How many arrived
         */
        uint32 Receive(std::span<Datagram> t_Datagrams, SocketResult& t_OutResult);

        /**
         * Sleeps until a datagram arrives, Wake is called, or the time is over. It can also return early for no
         * reason, so the caller looks at its clock again.
         *
         * @return True when there may be something to receive
         */
        bool Wait(std::chrono::nanoseconds t_Timeout);

        /** Makes Wait return now, or at its next call when no thread waits. */
        void Wake();

        /** The bound address, with the port that the OS picked. */
        NetEndpoint LocalEndpoint() const;

    private:
        /** What the OS needs. Each file in src/Platform has its own. */
        struct State;

        explicit UdpSocket(std::unique_ptr<State> t_State);

        std::unique_ptr<State> m_State;
    };
} // namespace Fling
