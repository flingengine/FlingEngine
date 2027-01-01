#pragma once

#include "FlingIntegers.h"
#include "NetEndpoint.h"

#include <span>

namespace Fling
{
    /** The largest payload of one UDP datagram over IPv4. Nothing larger can be sent or received. */
    inline constexpr uint32 MaxDatagramBytes = 65507;

    /** Why a call of a socket or a transport stopped. */
    enum class SocketResult : uint8
    {
        Ok,
        /** Send: the buffer of the OS is full. Receive: nothing has arrived. Try again later. */
        WouldBlock,
        /** The datagram is larger than the network can take in one piece. */
        TooBig,
        /** There is no way to this address from this socket. */
        Unreachable,
        /** The socket is not open (it was moved from). TCP receive: the other side has finished, and all was received.
         */
        Closed,
        Failed,
    };

    /** One datagram, in memory that the caller owns. */
    struct Datagram
    {
        NetEndpoint Remote;
        std::span<uint8> Bytes;

        /**
         * The address of this machine. Receive: the one that the datagram came to. Send: the one to send it from, or
         * IpAddress::Any to let the OS pick. A server on a machine with several addresses must answer from the one that
         * the client knows, or the client and its router drop the answer.
         */
        IpAddress Local = IpAddress::Any();
    };
} // namespace Fling
