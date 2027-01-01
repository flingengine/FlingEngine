#pragma once

#include "Datagram.h"
#include "FlingIntegers.h"
#include "NetCoreAPI.h"
#include "NetEndpoint.h"
#include "Strings/String.h"

#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>

namespace Fling
{
    /** What TcpSocket::Wait waits for. An error of the connection always ends the wait. */
    enum class TcpWait : uint8
    {
        /** Bytes to receive, or the end of the connection. It stays true until all is received, and after the end. */
        Receive,
        /** Room to send. There is nearly always room, so use it only after Send gave WouldBlock. */
        Send,
        ReceiveOrSend,
    };

    /**
     * One TCP connection: a stream of bytes, in order, with no message boundaries. For tools, databases and other
     * systems that are not the simulation. Game traffic uses the packet protocol over UDP, because one lost TCP segment
     * holds back everything after it.
     *
     * It has no encryption. It never blocks, except in Wait. Move only.
     *
     * The destructor closes the connection. Bytes that were sent but have not arrived can then be lost. To be sure that
     * the other side got them all, call FinishSending, then receive until the result is Closed.
     *
     * One thread uses it. Only Wake may be called from another thread, while the socket is open and is not moved.
     */
    class NETCORE_API TcpSocket
    {
    public:
        /**
         * Starts to connect, and does not wait for the other side. FinishConnect tells how it went.
         *
         * @return Nothing, and a text in t_OutError, when it cannot even start
         */
        static std::optional<TcpSocket> Connect(const NetEndpoint& t_Remote, String& t_OutError);

        ~TcpSocket();
        TcpSocket(TcpSocket&& t_Other) noexcept;
        TcpSocket& operator=(TcpSocket&& t_Other) noexcept;
        TcpSocket(const TcpSocket&) = delete;
        TcpSocket& operator=(const TcpSocket&) = delete;

        /**
         * WouldBlock while it connects, then Ok. Unreachable or Failed, and a text in t_OutError, when it could not
         * connect. The OS can take minutes to give up, so the caller has its own time limit. A socket from TcpListener
         * is always connected.
         */
        SocketResult FinishConnect(String& t_OutError);

        /**
         * Gives bytes to the OS. It can take only a part of them: send the rest later.
         *
         * @param t_OutResult  Ok when the OS took all of them. WouldBlock when its buffer is full, or while it
         *                     connects. Failed when the connection is broken.
         * @return How many bytes the OS took
         */
        std::size_t Send(std::span<const uint8> t_Bytes, SocketResult& t_OutResult);

        /**
         * Copies bytes that have arrived. One Send of the other side can arrive in pieces, or together with the next
         * one.
         *
         * Closed means that the other side has finished, and all of its bytes were received. Failed means that the
         * connection broke, so bytes can be missing. After Failed it never becomes Closed.
         *
         * @param t_OutResult  Ok when there were bytes (or the buffer is empty), WouldBlock when there are none yet
         * @return How many bytes were copied
         */
        std::size_t Receive(std::span<uint8> t_Buffer, SocketResult& t_OutResult);

        /**
         * Tells the other side that no more bytes come. This side can still receive. While it connects, this is done
         * once it is connected.
         */
        void FinishSending();

        /**
         * Sleeps until the socket is ready, Wake is called, or the time is over. While it connects, it sleeps until
         * that is done, whatever t_For is. It can also return early for no reason.
         *
         * @return True when a call may do something
         */
        bool Wait(std::chrono::nanoseconds t_Timeout, TcpWait t_For = TcpWait::Receive);

        /** Makes Wait return now, or at its next call when no thread waits. */
        void Wake();

        NetEndpoint LocalEndpoint() const;
        NetEndpoint RemoteEndpoint() const;

    private:
        friend class TcpListener;

        /** What the OS needs. Each file in src/Platform has its own. */
        struct State;

        explicit TcpSocket(std::unique_ptr<State> t_State);

        std::unique_ptr<State> m_State;
    };
} // namespace Fling
