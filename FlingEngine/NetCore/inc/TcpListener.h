#pragma once

#include "FlingIntegers.h"
#include "IpAddress.h"
#include "NetCoreAPI.h"
#include "NetEndpoint.h"
#include "Strings/String.h"
#include "TcpSocket.h"

#include <chrono>
#include <memory>
#include <optional>
#include <span>

namespace Fling
{
    struct TcpListenerDesc
    {
        /**
         * Where to listen. The default is only this machine, and a port that the OS picks. IpAddress::Any lets other
         * machines connect, so the user of the socket must then check who they are.
         */
        NetEndpoint Local{IpAddress::Loopback(), 0};

        /** How many connections can wait for Accept. The OS may allow less. */
        uint32 Backlog = 64;
    };

    /** One connection for TcpListener::WaitForAny. */
    struct TcpWaitItem
    {
        TcpSocket* Socket = nullptr;
        TcpWait For = TcpWait::Receive;

        /** Out: what TcpSocket::Wait would return for this socket. */
        bool IsReady = false;
    };

    /**
     * Accepts TCP connections on a port. It never blocks, except in Wait. Move only. The destructor closes the port,
     * and the connections that were accepted stay open. The threads are as for TcpSocket.
     *
     * On Windows, Open can fail while connections of an earlier listener on the same port are still open. The option
     * that would allow it also lets another program take the port.
     */
    class NETCORE_API TcpListener
    {
    public:
        static std::optional<TcpListener> Open(const TcpListenerDesc& t_Desc, String& t_OutError);

        ~TcpListener();
        TcpListener(TcpListener&& t_Other) noexcept;
        TcpListener& operator=(TcpListener&& t_Other) noexcept;
        TcpListener(const TcpListener&) = delete;
        TcpListener& operator=(const TcpListener&) = delete;

        /**
         * The next connection, or nothing. The OS can refuse one, for example because the process has too many open
         * sockets. That connection can be lost, and the listener stays open. Wait can return at once then, so pause
         * before the next try.
         *
         * @param t_OutResult  Ok with a connection, WouldBlock when none waits, Failed when the OS refused
         */
        std::optional<TcpSocket> Accept(SocketResult& t_OutResult);

        /** Sleeps until a connection waits, Wake is called, or the time is over. It can also return early. */
        bool Wait(std::chrono::nanoseconds t_Timeout);

        /**
         * Wait for one thread that serves many connections: sleeps until a connection waits for Accept, one of the
         * sockets is ready, Wake of this listener is called, or the time is over. Wake of one of the sockets does not
         * end it. It can also return early.
         *
         * @param t_Sockets         Open sockets of any listener, or from Connect. It sets IsReady of each
         * @param t_ForConnections  False after Accept gave Failed, to serve the sockets during the pause
         * @return True when a connection waits for Accept. Always false without t_ForConnections
         */
        bool
        WaitForAny(std::chrono::nanoseconds t_Timeout, std::span<TcpWaitItem> t_Sockets, bool t_ForConnections = true);

        /** Makes Wait or WaitForAny return now, or at its next call when no thread waits. */
        void Wake();

        /** The bound address, with the port that the OS picked. */
        NetEndpoint LocalEndpoint() const;

    private:
        struct State;

        explicit TcpListener(std::unique_ptr<State> t_State);

        std::unique_ptr<State> m_State;
    };
} // namespace Fling
