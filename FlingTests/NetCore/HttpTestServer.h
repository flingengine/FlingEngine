#pragma once

#include "IpAddress.h"
#include "NetEndpoint.h"
#include "TcpListener.h"
#include "TcpSocket.h"
#include "Threading/Thread.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <list>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace Fling::Tests
{
    /** One connection of an HttpTestServer, on a thread of its own. */
    class HttpTestPeer
    {
    public:
        HttpTestPeer(TcpSocket t_Socket, const std::atomic<bool>& t_IsStopping)
            : m_Socket(std::move(t_Socket)), m_IsStopping(t_IsStopping)
        {
        }

        /** The request with its body, or what came before the client closed the connection. */
        String ReadRequest()
        {
            String Text;
            while (!IsComplete(Text) && ReadSome(Text))
            {
            }
            return Text;
        }

        void Send(const StringView t_Text)
        {
            std::span<const uint8> Left(reinterpret_cast<const uint8*>(t_Text.data()), t_Text.size());
            SocketResult Result = SocketResult::Ok;
            while (!Left.empty() && !m_IsStopping && (Result == SocketResult::Ok || Result == SocketResult::WouldBlock))
            {
                Left = Left.subspan(m_Socket->Send(Left, Result));
                if (Result == SocketResult::WouldBlock)
                {
                    m_Socket->Wait(std::chrono::milliseconds(10), TcpWait::Send);
                }
            }
        }

        /** Ends this side, and waits until the client has all of it. */
        void Finish()
        {
            m_Socket->FinishSending();
            WaitForClose();
        }

        /** Breaks the connection. Nothing else may be called after this. */
        void Close() { m_Socket.reset(); }

        /** True when the client closed the connection, false when the server stopped first. */
        bool WaitForClose()
        {
            String Ignored;
            while (ReadSome(Ignored))
            {
            }
            return !m_IsStopping;
        }

    private:
        static bool IsComplete(const StringView t_Text)
        {
            const std::size_t End = t_Text.find("\r\n\r\n");
            if (End == StringView::npos)
            {
                return false;
            }
            const std::size_t Length = t_Text.find("Content-Length: ");
            const std::size_t Size = Length < End ? std::stoul(String(t_Text.substr(Length + 16, 20))) : 0;
            return t_Text.size() >= End + 4 + Size;
        }

        /** False at the end. */
        bool ReadSome(String& t_InOutText)
        {
            uint8 Buffer[4096];
            while (!m_IsStopping)
            {
                SocketResult Result = SocketResult::Ok;
                const std::size_t Size = m_Socket->Receive(Buffer, Result);
                if (Size > 0)
                {
                    t_InOutText.append(reinterpret_cast<const char*>(Buffer), Size);
                    return true;
                }
                if (Result != SocketResult::WouldBlock)
                {
                    return false;
                }
                m_Socket->Wait(std::chrono::milliseconds(10));
            }
            return false;
        }

        std::optional<TcpSocket> m_Socket;
        const std::atomic<bool>& m_IsStopping;
    };

    /** A small HTTP server on localhost. t_Handler runs on a thread for each connection. */
    class HttpTestServer
    {
    public:
        using HandlerFn = std::function<void(HttpTestPeer&)>;

        explicit HttpTestServer(HandlerFn t_Handler, const IpAddress& t_Address = IpAddress::Loopback())
            : m_Handler(std::move(t_Handler))
        {
            String Error;
            m_Listener = TcpListener::Open({.Local = {t_Address, 0}}, Error);
            if (m_Listener)
            {
                m_Port = m_Listener->LocalEndpoint().Port;
                m_Thread = Thread::Create({.Name = "HTTP Server"}, [this]() { Run(); });
            }
        }

        ~HttpTestServer()
        {
            m_IsStopping = true;
            m_Thread.reset();
            m_Peers.clear();
        }

        HttpTestServer(const HttpTestServer&) = delete;
        HttpTestServer& operator=(const HttpTestServer&) = delete;

        bool IsOpen() const { return m_Thread != nullptr; }

        String Url(const StringView t_Target) const
        {
            return "http://127.0.0.1:" + std::to_string(m_Port) + String(t_Target);
        }

        uint16 Port() const { return m_Port; }

        uint32 ConnectionCount() const { return m_Count; }

    private:
        void Run()
        {
            while (!m_IsStopping)
            {
                SocketResult Result = SocketResult::Ok;
                std::optional<TcpSocket> Socket = m_Listener->Accept(Result);
                if (!Socket)
                {
                    m_Listener->Wait(std::chrono::milliseconds(10));
                    continue;
                }
                ++m_Count;
                auto Peer = std::make_shared<HttpTestPeer>(std::move(*Socket), m_IsStopping);
                m_Peers.push_back(Thread::Create({.Name = "HTTP Peer"}, [this, Peer]() { m_Handler(*Peer); }));
            }
        }

        HandlerFn m_Handler;
        std::atomic<bool> m_IsStopping{false};
        std::atomic<uint32> m_Count{0};
        std::optional<TcpListener> m_Listener;
        uint16 m_Port = 0;
        std::shared_ptr<Thread> m_Thread;

        /** Only the thread of the server uses it, until that has ended. */
        std::list<std::shared_ptr<Thread>> m_Peers;
    };
} // namespace Fling::Tests
