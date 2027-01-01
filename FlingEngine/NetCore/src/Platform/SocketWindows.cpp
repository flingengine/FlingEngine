#include "Platform.h"

#if FLING_WINDOWS

#include "HostLookup.h"
#include "MathUtils.h"
#include "TcpListener.h"
#include "TcpSocket.h"
#include "UdpSocket.h"

// Not alphabetical: winsock2.h must come before ws2tcpip.h
// clang-format off
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
// clang-format on

#include <array>
#include <cstring>
#include <system_error>
#include <utility>

namespace Fling
{
    namespace
    {
        // The headers of MinGW and MSVC keep these in different files (SIO_UDP_CONNRESET, SIO_UDP_NETRESET)
        constexpr DWORD UdpConnReset = IOC_IN | IOC_VENDOR | 12;
        constexpr DWORD UdpNetReset = IOC_IN | IOC_VENDOR | 15;

        /** Winsock counts these, so each user has its own. */
        class WinsockScope
        {
        public:
            WinsockScope()
            {
                WSADATA Data;
                m_Error = WSAStartup(MAKEWORD(2, 2), &Data);
            }

            ~WinsockScope()
            {
                if (m_Error == 0)
                {
                    WSACleanup();
                }
            }

            WinsockScope(const WinsockScope&) = delete;
            WinsockScope& operator=(const WinsockScope&) = delete;

            int Error() const { return m_Error; }

        private:
            int m_Error = 0;
        };

        String ErrorText(const StringView t_What, const int t_Error)
        {
            return String(t_What) + ": Windows sockets error " + std::to_string(t_Error);
        }

        /** The address in the form of the socket's family, or 0 when the socket cannot reach it. */
        int ToSockaddr(const NetEndpoint& t_Endpoint, const int t_Family, sockaddr_storage& t_Out)
        {
            std::memset(&t_Out, 0, sizeof(t_Out));
            if (t_Family == AF_INET6)
            {
                auto& V6 = reinterpret_cast<sockaddr_in6&>(t_Out);
                V6.sin6_family = AF_INET6;
                V6.sin6_port = htons(t_Endpoint.Port);
                std::memcpy(&V6.sin6_addr, t_Endpoint.Address.Bytes.data(), 16);
                return sizeof(sockaddr_in6);
            }
            const bool IsAny = t_Endpoint.Address == IpAddress::Any();
            if (!t_Endpoint.Address.IsV4() && !IsAny)
            {
                return 0;
            }
            auto& V4 = reinterpret_cast<sockaddr_in&>(t_Out);
            V4.sin_family = AF_INET;
            V4.sin_port = htons(t_Endpoint.Port);
            std::memcpy(&V4.sin_addr, t_Endpoint.Address.Bytes.data() + 12, 4);
            return sizeof(sockaddr_in);
        }

        NetEndpoint FromSockaddr(const sockaddr_storage& t_Address)
        {
            NetEndpoint Result;
            if (t_Address.ss_family == AF_INET6)
            {
                const auto& V6 = reinterpret_cast<const sockaddr_in6&>(t_Address);
                std::memcpy(Result.Address.Bytes.data(), &V6.sin6_addr, 16);
                Result.Port = ntohs(V6.sin6_port);
            }
            else if (t_Address.ss_family == AF_INET)
            {
                const auto& V4 = reinterpret_cast<const sockaddr_in&>(t_Address);
                Result.Address = IpAddress::FromV4(0, 0, 0, 0);
                std::memcpy(Result.Address.Bytes.data() + 12, &V4.sin_addr, 4);
                Result.Port = ntohs(V4.sin_port);
            }
            return Result;
        }

        /** Memory for the local address that goes with one datagram. */
        struct alignas(WSACMSGHDR) LocalMemory
        {
            std::array<char, WSA_CMSG_SPACE(sizeof(in6_pktinfo)) + WSA_CMSG_SPACE(sizeof(in_pktinfo))> Bytes;
        };

        /** Any when the OS did not say. */
        IpAddress ReadLocal(WSAMSG& t_Message)
        {
            IpAddress Result = IpAddress::Any();
            for (WSACMSGHDR* Part = WSA_CMSG_FIRSTHDR(&t_Message); Part != nullptr;
                 Part = WSA_CMSG_NXTHDR(&t_Message, Part))
            {
                if (Part->cmsg_level == IPPROTO_IPV6 && Part->cmsg_type == IPV6_PKTINFO)
                {
                    in6_pktinfo Info;
                    std::memcpy(&Info, WSA_CMSG_DATA(Part), sizeof(Info));
                    std::memcpy(Result.Bytes.data(), &Info.ipi6_addr, 16);
                }
                else if (Part->cmsg_level == IPPROTO_IP && Part->cmsg_type == IP_PKTINFO)
                {
                    in_pktinfo Info;
                    std::memcpy(&Info, WSA_CMSG_DATA(Part), sizeof(Info));
                    Result = IpAddress::FromV4(0, 0, 0, 0);
                    std::memcpy(Result.Bytes.data() + 12, &Info.ipi_addr, 4);
                }
            }
            return Result;
        }

        /** Makes the OS send from this address. IPv4 has its own form here, also on an IPv6 socket. */
        void WriteLocal(const IpAddress& t_Local, LocalMemory& t_Memory, WSAMSG& t_Out)
        {
            t_Memory.Bytes.fill(0);
            t_Out.Control.buf = t_Memory.Bytes.data();
            t_Out.Control.len = static_cast<ULONG>(t_Memory.Bytes.size());
            WSACMSGHDR* const Part = WSA_CMSG_FIRSTHDR(&t_Out);
            if (t_Local.IsV4())
            {
                in_pktinfo Info{};
                std::memcpy(&Info.ipi_addr, t_Local.Bytes.data() + 12, 4);
                Part->cmsg_level = IPPROTO_IP;
                Part->cmsg_type = IP_PKTINFO;
                Part->cmsg_len = WSA_CMSG_LEN(sizeof(Info));
                std::memcpy(WSA_CMSG_DATA(Part), &Info, sizeof(Info));
                t_Out.Control.len = static_cast<ULONG>(WSA_CMSG_SPACE(sizeof(Info)));
            }
            else
            {
                in6_pktinfo Info{};
                std::memcpy(&Info.ipi6_addr, t_Local.Bytes.data(), 16);
                Part->cmsg_level = IPPROTO_IPV6;
                Part->cmsg_type = IPV6_PKTINFO;
                Part->cmsg_len = WSA_CMSG_LEN(sizeof(Info));
                std::memcpy(WSA_CMSG_DATA(Part), &Info, sizeof(Info));
                t_Out.Control.len = static_cast<ULONG>(WSA_CMSG_SPACE(sizeof(Info)));
            }
        }

        SocketResult SendError(const int t_Error)
        {
            switch (t_Error)
            {
            case WSAEWOULDBLOCK:
            case WSAENOBUFS:
                return SocketResult::WouldBlock;
            case WSAEMSGSIZE:
                return SocketResult::TooBig;
            case WSAEHOSTUNREACH:
            case WSAEHOSTDOWN:
            case WSAENETUNREACH:
            case WSAENETDOWN:
            case WSAEADDRNOTAVAIL:
            case WSAEAFNOSUPPORT:
            case WSAECONNREFUSED:
            case WSAEACCES:
            case WSAEINVAL:
                return SocketResult::Unreachable;
            default:
                return SocketResult::Failed;
            }
        }

        int SetOption(const SOCKET t_Socket, const int t_Level, const int t_Option, const DWORD t_Value)
        {
            return setsockopt(t_Socket, t_Level, t_Option, reinterpret_cast<const char*>(&t_Value), sizeof(t_Value));
        }

        /** Opens and binds a socket of one family. INVALID_SOCKET, and the error in t_OutError, when that fails. */
        SOCKET OpenFamily(const int t_Family, const int t_Type, const NetEndpoint& t_Local, int& t_OutError)
        {
            const SOCKET Handle =
                WSASocketW(t_Family, t_Type, 0, nullptr, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
            if (Handle == INVALID_SOCKET)
            {
                t_OutError = WSAGetLastError();
                return INVALID_SOCKET;
            }

            sockaddr_storage Address;
            const int Length = ToSockaddr(t_Local, t_Family, Address);
            // Without the exclusive use, another program can bind the same port and take the packets
            const bool Ready = SetOption(Handle, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1) == 0 &&
                               (t_Family != AF_INET6 || SetOption(Handle, IPPROTO_IPV6, IPV6_V6ONLY, 0) == 0);
            if (!Ready || bind(Handle, reinterpret_cast<const sockaddr*>(&Address), Length) != 0)
            {
                t_OutError = WSAGetLastError();
                closesocket(Handle);
                return INVALID_SOCKET;
            }
            return Handle;
        }

        /** What select says about a socket now. */
        struct Readiness
        {
            bool Read = false;
            bool Write = false;
            /** Connecting failed. */
            bool Error = false;
        };

        Readiness Look(const SOCKET t_Socket)
        {
            fd_set Read;
            fd_set Write;
            fd_set Error;
            FD_ZERO(&Read);
            FD_ZERO(&Write);
            FD_ZERO(&Error);
            FD_SET(t_Socket, &Read);
            FD_SET(t_Socket, &Write);
            FD_SET(t_Socket, &Error);
            const timeval NoWait{};
            if (select(0, &Read, &Write, &Error, &NoWait) <= 0)
            {
                return {};
            }
            return {FD_ISSET(t_Socket, &Read) != 0, FD_ISSET(t_Socket, &Write) != 0, FD_ISSET(t_Socket, &Error) != 0};
        }

        /** True when a TCP connection that is ready to read has an error, not bytes or a clean end. */
        bool IsBroken(const SOCKET t_Socket)
        {
            char Byte = 0;
            return recv(t_Socket, &Byte, 1, MSG_PEEK) == SOCKET_ERROR && WSAGetLastError() != WSAEWOULDBLOCK;
        }

        enum class WaitFor : uint8
        {
            Read,
            Write,
            ReadOrWrite,
            Connect,
        };

        bool IsReady(const SOCKET t_Socket, const WaitFor t_For)
        {
            const Readiness Now = Look(t_Socket);
            switch (t_For)
            {
            case WaitFor::Read:
                return Now.Read;
            case WaitFor::Write:
                return Now.Write || (Now.Read && IsBroken(t_Socket));
            case WaitFor::ReadOrWrite:
                return Now.Read || Now.Write;
            case WaitFor::Connect:
                return Now.Write || Now.Error;
            }
            return true;
        }

        /** A socket and the events for its Wait. Closes them. */
        struct OsSocket
        {
            WinsockScope Winsock;
            SOCKET Handle = INVALID_SOCKET;
            WSAEVENT SocketEvent = WSA_INVALID_EVENT;
            WSAEVENT WakeEvent = WSA_INVALID_EVENT;
            int Family = AF_UNSPEC;

            OsSocket() = default;
            OsSocket(const OsSocket&) = delete;
            OsSocket& operator=(const OsSocket&) = delete;

            ~OsSocket()
            {
                if (Handle != INVALID_SOCKET)
                {
                    closesocket(Handle);
                }
                if (SocketEvent != WSA_INVALID_EVENT)
                {
                    WSACloseEvent(SocketEvent);
                }
                if (WakeEvent != WSA_INVALID_EVENT)
                {
                    WSACloseEvent(WakeEvent);
                }
            }

            /** Makes the events. */
            bool MakeEvents(String& t_OutError)
            {
                if (Winsock.Error() != 0)
                {
                    t_OutError = ErrorText("WSAStartup", Winsock.Error());
                    return false;
                }
                SocketEvent = WSACreateEvent();
                WakeEvent = WSACreateEvent();
                if (SocketEvent == WSA_INVALID_EVENT || WakeEvent == WSA_INVALID_EVENT)
                {
                    t_OutError = ErrorText("could not make the events of a socket", WSAGetLastError());
                    return false;
                }
                return true;
            }

            /** Sets SocketEvent for these network events. It also makes the socket non-blocking. */
            bool Select(const long t_NetworkEvents, String& t_OutError)
            {
                if (WSAEventSelect(Handle, SocketEvent, t_NetworkEvents) != 0)
                {
                    t_OutError = ErrorText("WSAEventSelect", WSAGetLastError());
                    return false;
                }
                return true;
            }

            /** Opens and binds it. IpAddress::Any serves both families, or IPv4 on a machine with no IPv6. */
            bool OpenBound(const int t_Type, const NetEndpoint& t_Local, const StringView t_What, String& t_OutError)
            {
                if (!MakeEvents(t_OutError))
                {
                    return false;
                }
                int Error = 0;
                Family = t_Local.Address.IsV4() ? AF_INET : AF_INET6;
                Handle = OpenFamily(Family, t_Type, t_Local, Error);

                // No IPv6 on this machine. Another error, such as a port in use, is one that the caller must see
                const bool NoV6 = Error == WSAEAFNOSUPPORT || Error == WSAEADDRNOTAVAIL || Error == WSAEPROTONOSUPPORT;
                if (Handle == INVALID_SOCKET && NoV6 && t_Local.Address == IpAddress::Any())
                {
                    Family = AF_INET;
                    Handle = OpenFamily(AF_INET, t_Type, t_Local, Error);
                }
                if (Handle == INVALID_SOCKET)
                {
                    t_OutError = ErrorText(String(t_What) + " on " + t_Local.ToString(), Error);
                    return false;
                }
                return true;
            }

            /** Sleeps until it is ready, a wake, or the end of the time. */
            bool Wait(const std::chrono::nanoseconds t_Timeout, const WaitFor t_For) const
            {
                // The event is set once for each change, not for as long as there is data. So clear it, then look: what
                // comes after the look sets it again, or was there for the look to see.
                WSAResetEvent(SocketEvent);
                const bool Ready = IsReady(Handle, t_For);
                Sleep(Ready ? std::chrono::nanoseconds(0) : t_Timeout);
                return Ready || IsReady(Handle, t_For);
            }

            /** Sleeps until SocketEvent, a wake, or the end of the time. */
            void Sleep(const std::chrono::nanoseconds t_Timeout) const
            {
                // Rounded up to milliseconds, so a short wait does not become a spin
                constexpr int64 MsNs = 1'000'000;
                const int64 Nanoseconds = Math::Clamp<int64>(t_Timeout.count(), 0, 3'600'000 * MsNs);
                const DWORD Milliseconds = static_cast<DWORD>((Nanoseconds + MsNs - 1) / MsNs);
                const std::array<WSAEVENT, 2> Events = {WakeEvent, SocketEvent};
                const DWORD Result = WSAWaitForMultipleEvents(2, Events.data(), FALSE, Milliseconds, FALSE);
                if (Result == WSA_WAIT_EVENT_0)
                {
                    WSAResetEvent(WakeEvent);
                }
            }

            NetEndpoint LocalEndpoint() const
            {
                sockaddr_storage Address{};
                int Length = sizeof(Address);
                if (getsockname(Handle, reinterpret_cast<sockaddr*>(&Address), &Length) != 0)
                {
                    return {};
                }
                return FromSockaddr(Address);
            }
        };

        /** The events of a TCP connection. */
        constexpr long TcpEvents = FD_CONNECT | FD_READ | FD_WRITE | FD_CLOSE;

        SocketResult ConnectError(const int t_Error)
        {
            if (t_Error == WSAETIMEDOUT)
            {
                return SocketResult::Unreachable;
            }
            // WouldBlock would mean that it still connects
            const SocketResult Result = SendError(t_Error);
            return Result == SocketResult::Unreachable ? Result : SocketResult::Failed;
        }

        void SetTcpOptions(const SOCKET t_Handle)
        {
            // Urgent bytes are normal bytes of the stream. Else select reports them as an error
            SetOption(t_Handle, SOL_SOCKET, SO_OOBINLINE, 1);
            // Send gives small messages to the network at once. The OS would hold them to fill a segment
            SetOption(t_Handle, IPPROTO_TCP, TCP_NODELAY, 1);
        }
    } // namespace

    struct UdpSocket::State
    {
        OsSocket Os;
        /** These two are not in the import library. They know the local address of a datagram. Null: the OS has none.
         */
        LPFN_WSARECVMSG ReceiveAt = nullptr;
        LPFN_WSASENDMSG SendFrom = nullptr;
    };

    UdpSocket::UdpSocket(std::unique_ptr<State> t_State) : m_State(std::move(t_State))
    {
    }
    UdpSocket::~UdpSocket() = default;
    UdpSocket::UdpSocket(UdpSocket&& t_Other) noexcept = default;
    UdpSocket& UdpSocket::operator=(UdpSocket&& t_Other) noexcept = default;

    std::optional<UdpSocket> UdpSocket::Open(const UdpSocketDesc& t_Desc, String& t_OutError)
    {
        auto Made = std::make_unique<State>();
        if (!Made->Os.OpenBound(SOCK_DGRAM, t_Desc.Local, "could not open a UDP socket", t_OutError) ||
            !Made->Os.Select(FD_READ, t_OutError))
        {
            return std::nullopt;
        }

        // Else the next receive fails when an earlier datagram went to a port or a host that is gone. Receive also
        // skips these errors, so an OS that does not know the option is not a problem.
        BOOL Report = FALSE;
        DWORD Written = 0;
        WSAIoctl(Made->Os.Handle, UdpConnReset, &Report, sizeof(Report), nullptr, 0, &Written, nullptr, nullptr);
        WSAIoctl(Made->Os.Handle, UdpNetReset, &Report, sizeof(Report), nullptr, 0, &Written, nullptr, nullptr);

        // Do not split a datagram on the way: one that is too big fails with TooBig. The IPv4 option also holds for the
        // IPv4 traffic of an IPv6 socket, and Windows can refuse it there when the machine has no IPv4.
        const bool V4Set = SetOption(Made->Os.Handle, IPPROTO_IP, IP_DONTFRAGMENT, 1) == 0;
        const bool V6Set =
            Made->Os.Family == AF_INET6 && SetOption(Made->Os.Handle, IPPROTO_IPV6, IPV6_DONTFRAG, 1) == 0;
        if (!V4Set && !V6Set)
        {
            t_OutError = ErrorText("could not set \"don't fragment\"", WSAGetLastError());
            return std::nullopt;
        }

        // So that an answer goes out from the address that the client knows. With no such function the OS picks one
        const SOCKET Handle = Made->Os.Handle;
        const bool V4Asked = SetOption(Handle, IPPROTO_IP, IP_PKTINFO, 1) == 0;
        const bool V6Asked = Made->Os.Family == AF_INET6 && SetOption(Handle, IPPROTO_IPV6, IPV6_PKTINFO, 1) == 0;
        if (V4Asked || V6Asked)
        {
            GUID ReceiveId = WSAID_WSARECVMSG;
            GUID SendId = WSAID_WSASENDMSG;
            const auto Find = [Handle](GUID& t_Id, void* const t_Out, const DWORD t_Size)
            {
                DWORD Size = 0;
                WSAIoctl(Handle,
                         SIO_GET_EXTENSION_FUNCTION_POINTER,
                         &t_Id,
                         sizeof(t_Id),
                         t_Out,
                         t_Size,
                         &Size,
                         nullptr,
                         nullptr);
            };
            Find(ReceiveId, &Made->ReceiveAt, sizeof(Made->ReceiveAt));
            Find(SendId, &Made->SendFrom, sizeof(Made->SendFrom));
        }

        // The OS gives what it allows. A smaller buffer is not an error
        constexpr uint32 MaxBuffer = 1u << 30;
        SetOption(Made->Os.Handle, SOL_SOCKET, SO_SNDBUF, Math::Min(t_Desc.SendBufferBytes, MaxBuffer));
        SetOption(Made->Os.Handle, SOL_SOCKET, SO_RCVBUF, Math::Min(t_Desc.ReceiveBufferBytes, MaxBuffer));
        return UdpSocket(std::move(Made));
    }

    uint32 UdpSocket::Send(const std::span<const Datagram> t_Datagrams, SocketResult& t_OutResult)
    {
        if (m_State == nullptr)
        {
            t_OutResult = SocketResult::Closed;
            return 0;
        }

        uint32 Sent = 0;
        for (const Datagram& Item : t_Datagrams)
        {
            sockaddr_storage Address;
            const int Length = ToSockaddr(Item.Remote, m_State->Os.Family, Address);
            if (Length == 0 || Item.Remote.Port == 0)
            {
                t_OutResult = SocketResult::Unreachable;
                return Sent;
            }
            if (Item.Bytes.size() > MaxDatagramBytes)
            {
                t_OutResult = SocketResult::TooBig;
                return Sent;
            }
            // As in Receive, no null buffer
            char Nothing = 0;
            WSABUF Buffer{static_cast<ULONG>(Item.Bytes.size()),
                          Item.Bytes.empty() ? &Nothing : reinterpret_cast<char*>(Item.Bytes.data())};
            int Error = 0;
            DWORD Written = 0;
            if (Item.Local != IpAddress::Any() && m_State->SendFrom != nullptr)
            {
                LocalMemory Memory;
                WSAMSG Message{};
                Message.name = reinterpret_cast<sockaddr*>(&Address);
                Message.namelen = Length;
                Message.lpBuffers = &Buffer;
                Message.dwBufferCount = 1;
                WriteLocal(Item.Local, Memory, Message);
                if (m_State->SendFrom(m_State->Os.Handle, &Message, 0, &Written, nullptr, nullptr) == SOCKET_ERROR)
                {
                    Error = WSAGetLastError();
                }
            }
            else if (sendto(m_State->Os.Handle,
                            Buffer.buf,
                            static_cast<int>(Buffer.len),
                            0,
                            reinterpret_cast<const sockaddr*>(&Address),
                            Length) == SOCKET_ERROR)
            {
                Error = WSAGetLastError();
            }
            if (Error != 0)
            {
                t_OutResult = SendError(Error);
                return Sent;
            }
            ++Sent;
        }
        t_OutResult = SocketResult::Ok;
        return Sent;
    }

    uint32 UdpSocket::Receive(const std::span<Datagram> t_Datagrams, SocketResult& t_OutResult)
    {
        if (m_State == nullptr)
        {
            t_OutResult = SocketResult::Closed;
            return 0;
        }

        uint32 Received = 0;
        uint32 Skipped = 0;
        t_OutResult = SocketResult::WouldBlock;
        while (Received < t_Datagrams.size())
        {
            Datagram& Item = t_Datagrams[Received];
            sockaddr_storage Address{};
            int Length = sizeof(Address);
            // A null buffer is an error even for a length of 0
            char Nothing = 0;
            const int Size = static_cast<int>(Math::Min<std::size_t>(Item.Bytes.size(), MaxDatagramBytes));
            DWORD Bytes = 0;
            int Error = 0;
            IpAddress Local = IpAddress::Any();
            if (m_State->ReceiveAt != nullptr)
            {
                LocalMemory Memory;
                WSABUF Buffer{static_cast<ULONG>(Size),
                              Size > 0 ? reinterpret_cast<char*>(Item.Bytes.data()) : &Nothing};
                WSAMSG Message{};
                Message.name = reinterpret_cast<sockaddr*>(&Address);
                Message.namelen = Length;
                Message.lpBuffers = &Buffer;
                Message.dwBufferCount = 1;
                Message.Control.buf = Memory.Bytes.data();
                Message.Control.len = static_cast<ULONG>(Memory.Bytes.size());
                const int Result = m_State->ReceiveAt(m_State->Os.Handle, &Message, &Bytes, nullptr, nullptr);
                Error = Result == SOCKET_ERROR ? WSAGetLastError() : 0;
                if (Error == 0 && (Message.dwFlags & MSG_TRUNC) != 0)
                {
                    Error = WSAEMSGSIZE;
                }
                Local = Error == 0 ? ReadLocal(Message) : Local;
            }
            else
            {
                const int Result = recvfrom(m_State->Os.Handle,
                                            Size > 0 ? reinterpret_cast<char*>(Item.Bytes.data()) : &Nothing,
                                            Size,
                                            0,
                                            reinterpret_cast<sockaddr*>(&Address),
                                            &Length);
                Error = Result == SOCKET_ERROR ? WSAGetLastError() : 0;
                Bytes = Result == SOCKET_ERROR ? 0 : static_cast<DWORD>(Result);
            }
            if (Error == WSAECONNRESET || Error == WSAENETRESET)
            {
                // About a datagram that this socket sent. A limit, so that a flood cannot keep the caller here
                if (++Skipped > 1024)
                {
                    break;
                }
                continue;
            }
            if (Error != 0 && Error != WSAEMSGSIZE)
            {
                if (Error != WSAEWOULDBLOCK)
                {
                    t_OutResult = SocketResult::Failed;
                }
                break;
            }
            // WSAEMSGSIZE: it did not fit, and the rest of it is gone
            Item.Remote = FromSockaddr(Address);
            Item.Local = Local;
            Item.Bytes = Item.Bytes.first(Error == 0 ? static_cast<std::size_t>(Bytes) : 0);
            ++Received;
        }
        if (Received > 0)
        {
            t_OutResult = SocketResult::Ok;
        }
        return Received;
    }

    bool UdpSocket::Wait(const std::chrono::nanoseconds t_Timeout)
    {
        return m_State != nullptr && m_State->Os.Wait(t_Timeout, WaitFor::Read);
    }

    void UdpSocket::Wake()
    {
        if (m_State != nullptr)
        {
            WSASetEvent(m_State->Os.WakeEvent);
        }
    }

    NetEndpoint UdpSocket::LocalEndpoint() const
    {
        return m_State != nullptr ? m_State->Os.LocalEndpoint() : NetEndpoint{};
    }

    struct TcpSocket::State
    {
        OsSocket Os;
        NetEndpoint Remote;
        /** WouldBlock while it connects, Ok when it is connected, else why it could not. */
        SocketResult Connection = SocketResult::WouldBlock;
        String Error;
        /** The connection broke. The OS can report that only once, and then act as if it ended well. */
        bool Broken = false;
        /** Connecting ended, and neither FinishConnect nor Wait has told the caller. */
        bool ConnectNews = false;
        /** The event that the OS sets for this socket: its own, or the one of a listener (WaitForAny). */
        WSAEVENT Event = WSA_INVALID_EVENT;
        /** What sets that event. */
        long Events = 0;
        /** FinishSending was called while it connected. */
        bool FinishWhenConnected = false;

        void UpdateConnect()
        {
            if (Connection != SocketResult::WouldBlock)
            {
                return;
            }
            const Readiness Now = Look(Os.Handle);
            if (!Now.Error && !Now.Write)
            {
                return;
            }
            ConnectNews = true;
            if (Now.Error)
            {
                int Code = 0;
                int Length = sizeof(Code);
                getsockopt(Os.Handle, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&Code), &Length);
                Connection = Code != 0 ? ConnectError(Code) : SocketResult::Failed;
                Error = ErrorText("could not connect to " + Remote.ToString(), Code);
            }
            else if (Os.LocalEndpoint() == Remote)
            {
                // On one machine, a socket can get the port that it connects to, and then it talks to itself
                Connection = SocketResult::Unreachable;
                Error = "nothing listens on " + Remote.ToString();
            }
            else
            {
                Connection = SocketResult::Ok;
                if (FinishWhenConnected)
                {
                    shutdown(Os.Handle, SD_SEND);
                }
            }
        }

        /** True when a wait must not sleep: connecting ended and the caller does not know it yet, or it failed. */
        bool HasNews()
        {
            UpdateConnect();
            const bool IsOver = Connection != SocketResult::WouldBlock && Connection != SocketResult::Ok;
            return std::exchange(ConnectNews, false) || IsOver;
        }

        /** Makes the OS set this event for what the wait is for. If that fails, a wait ends at its time. */
        void SelectFor(const TcpWait t_For, const WSAEVENT t_Event)
        {
            // To wait for room only, leave FD_READ out. With unread bytes, each look of IsBroken would set it again,
            // and the wait would never sleep
            const bool RoomOnly = Connection == SocketResult::Ok && t_For == TcpWait::Send;
            const long Wanted = RoomOnly ? TcpEvents & ~FD_READ : TcpEvents;
            if ((Event != t_Event || Events != Wanted) && WSAEventSelect(Os.Handle, t_Event, Wanted) == 0)
            {
                Event = t_Event;
                Events = Wanted;
            }
        }

        /** What to look for. */
        WaitFor LookFor(const TcpWait t_For) const
        {
            if (Connection == SocketResult::WouldBlock)
            {
                return WaitFor::Connect;
            }
            return t_For == TcpWait::Receive ? WaitFor::Read
                   : t_For == TcpWait::Send  ? WaitFor::Write
                                             : WaitFor::ReadOrWrite;
        }
    };

    TcpSocket::TcpSocket(std::unique_ptr<State> t_State) : m_State(std::move(t_State))
    {
    }
    TcpSocket::~TcpSocket() = default;
    TcpSocket::TcpSocket(TcpSocket&& t_Other) noexcept = default;
    TcpSocket& TcpSocket::operator=(TcpSocket&& t_Other) noexcept = default;

    std::optional<TcpSocket> TcpSocket::Connect(const NetEndpoint& t_Remote, String& t_OutError)
    {
        if (t_Remote.Port == 0 || t_Remote.Address == IpAddress::Any() ||
            t_Remote.Address == IpAddress::FromV4(0, 0, 0, 0))
        {
            t_OutError = "cannot connect to " + t_Remote.ToString() + ": it needs an address and a port";
            return std::nullopt;
        }

        auto Made = std::make_unique<State>();
        if (!Made->Os.MakeEvents(t_OutError))
        {
            return std::nullopt;
        }
        Made->Remote = t_Remote;
        Made->Os.Family = t_Remote.Address.IsV4() ? AF_INET : AF_INET6;
        Made->Os.Handle =
            WSASocketW(Made->Os.Family, SOCK_STREAM, 0, nullptr, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
        if (Made->Os.Handle == INVALID_SOCKET)
        {
            t_OutError = ErrorText("could not open a TCP socket", WSAGetLastError());
            return std::nullopt;
        }
        if (!Made->Os.Select(TcpEvents, t_OutError))
        {
            return std::nullopt;
        }
        SetTcpOptions(Made->Os.Handle);

        sockaddr_storage Address;
        const int Length = ToSockaddr(t_Remote, Made->Os.Family, Address);
        if (connect(Made->Os.Handle, reinterpret_cast<const sockaddr*>(&Address), Length) != 0)
        {
            const int Error = WSAGetLastError();
            if (Error != WSAEWOULDBLOCK)
            {
                t_OutError = ErrorText("could not connect to " + t_Remote.ToString(), Error);
                return std::nullopt;
            }
        }
        return TcpSocket(std::move(Made));
    }

    SocketResult TcpSocket::FinishConnect(String& t_OutError)
    {
        if (m_State == nullptr)
        {
            t_OutError = "the socket is not open";
            return SocketResult::Closed;
        }
        m_State->UpdateConnect();
        m_State->ConnectNews = false;
        t_OutError = m_State->Error;
        return m_State->Connection;
    }

    std::size_t TcpSocket::Send(const std::span<const uint8> t_Bytes, SocketResult& t_OutResult)
    {
        t_OutResult = SocketResult::Closed;
        if (m_State == nullptr)
        {
            return 0;
        }
        m_State->UpdateConnect();
        t_OutResult = m_State->Connection;
        if (t_OutResult != SocketResult::Ok)
        {
            return 0;
        }

        // The length of one call is an int
        constexpr std::size_t MaxPiece = 1u << 30;
        std::size_t Sent = 0;
        while (Sent < t_Bytes.size())
        {
            const std::span<const uint8> Rest = t_Bytes.subspan(Sent);
            const int Taken = send(m_State->Os.Handle,
                                   reinterpret_cast<const char*>(Rest.data()),
                                   static_cast<int>(Math::Min(Rest.size(), MaxPiece)),
                                   0);
            if (Taken <= 0)
            {
                const int Error = Taken == 0 ? WSAEWOULDBLOCK : WSAGetLastError();
                const bool Full = Error == WSAEWOULDBLOCK || Error == WSAENOBUFS;
                t_OutResult = Full ? SocketResult::WouldBlock : SocketResult::Failed;
                // WSAESHUTDOWN is about sending only: after FinishSending
                m_State->Broken = m_State->Broken || (!Full && Error != WSAESHUTDOWN);
                break;
            }
            Sent += static_cast<std::size_t>(Taken);
        }
        return Sent;
    }

    std::size_t TcpSocket::Receive(const std::span<uint8> t_Buffer, SocketResult& t_OutResult)
    {
        t_OutResult = SocketResult::Closed;
        if (m_State == nullptr)
        {
            return 0;
        }
        m_State->UpdateConnect();
        t_OutResult = m_State->Connection;
        if (t_OutResult != SocketResult::Ok || t_Buffer.empty())
        {
            return 0;
        }

        constexpr std::size_t MaxPiece = 1u << 30;
        const int Got = recv(m_State->Os.Handle,
                             reinterpret_cast<char*>(t_Buffer.data()),
                             static_cast<int>(Math::Min(t_Buffer.size(), MaxPiece)),
                             0);
        if (Got > 0)
        {
            return static_cast<std::size_t>(Got);
        }
        const bool Nothing = Got < 0 && WSAGetLastError() == WSAEWOULDBLOCK;
        m_State->Broken = m_State->Broken || (Got < 0 && !Nothing);
        t_OutResult = m_State->Broken ? SocketResult::Failed
                      : Nothing       ? SocketResult::WouldBlock
                                      : SocketResult::Closed;
        return 0;
    }

    void TcpSocket::FinishSending()
    {
        if (m_State == nullptr)
        {
            return;
        }
        // Now, it would stop the connection from being made (Linux), or do nothing (Windows)
        m_State->UpdateConnect();
        m_State->FinishWhenConnected = m_State->Connection == SocketResult::WouldBlock;
        if (m_State->Connection == SocketResult::Ok)
        {
            shutdown(m_State->Os.Handle, SD_SEND);
        }
    }

    bool TcpSocket::Wait(const std::chrono::nanoseconds t_Timeout, const TcpWait t_For)
    {
        if (m_State == nullptr)
        {
            return false;
        }
        if (m_State->HasNews())
        {
            return true;
        }
        m_State->SelectFor(t_For, m_State->Os.SocketEvent);
        return m_State->Os.Wait(t_Timeout, m_State->LookFor(t_For));
    }

    void TcpSocket::Wake()
    {
        if (m_State != nullptr)
        {
            WSASetEvent(m_State->Os.WakeEvent);
        }
    }

    NetEndpoint TcpSocket::LocalEndpoint() const
    {
        return m_State != nullptr ? m_State->Os.LocalEndpoint() : NetEndpoint{};
    }

    NetEndpoint TcpSocket::RemoteEndpoint() const
    {
        return m_State != nullptr ? m_State->Remote : NetEndpoint{};
    }

    struct TcpListener::State
    {
        OsSocket Os;
    };

    TcpListener::TcpListener(std::unique_ptr<State> t_State) : m_State(std::move(t_State))
    {
    }
    TcpListener::~TcpListener() = default;
    TcpListener::TcpListener(TcpListener&& t_Other) noexcept = default;
    TcpListener& TcpListener::operator=(TcpListener&& t_Other) noexcept = default;

    std::optional<TcpListener> TcpListener::Open(const TcpListenerDesc& t_Desc, String& t_OutError)
    {
        auto Made = std::make_unique<State>();
        if (!Made->Os.OpenBound(SOCK_STREAM, t_Desc.Local, "could not open a TCP listener", t_OutError) ||
            !Made->Os.Select(FD_ACCEPT, t_OutError))
        {
            return std::nullopt;
        }
        if (listen(Made->Os.Handle, static_cast<int>(Math::Clamp<uint32>(t_Desc.Backlog, 1, 65535))) != 0)
        {
            t_OutError = ErrorText("could not listen on " + t_Desc.Local.ToString(), WSAGetLastError());
            return std::nullopt;
        }
        return TcpListener(std::move(Made));
    }

    std::optional<TcpSocket> TcpListener::Accept(SocketResult& t_OutResult)
    {
        if (m_State == nullptr)
        {
            t_OutResult = SocketResult::Closed;
            return std::nullopt;
        }

        // A limit, so that a flood of broken connections cannot keep the caller here
        for (int32 Try = 0; Try < 64; ++Try)
        {
            sockaddr_storage Address{};
            int Length = sizeof(Address);
            const SOCKET Handle = accept(m_State->Os.Handle, reinterpret_cast<sockaddr*>(&Address), &Length);
            if (Handle != INVALID_SOCKET)
            {
                auto Made = std::make_unique<TcpSocket::State>();
                Made->Os.Handle = Handle;
                // Else a child process would get it
                SetHandleInformation(reinterpret_cast<HANDLE>(Handle), HANDLE_FLAG_INHERIT, 0);
                // It starts with the event of the listener. Select gives it its own
                String Text;
                if (!Made->Os.MakeEvents(Text) || !Made->Os.Select(TcpEvents, Text))
                {
                    t_OutResult = SocketResult::Failed;
                    return std::nullopt;
                }
                SetTcpOptions(Made->Os.Handle);
                Made->Os.Family = m_State->Os.Family;
                Made->Remote = FromSockaddr(Address);
                Made->Connection = SocketResult::Ok;
                t_OutResult = SocketResult::Ok;
                return TcpSocket(std::move(Made));
            }
            const int Error = WSAGetLastError();
            // WSAECONNRESET: the other side left while the connection waited here
            if (Error != WSAECONNRESET)
            {
                t_OutResult = Error == WSAEWOULDBLOCK ? SocketResult::WouldBlock : SocketResult::Failed;
                return std::nullopt;
            }
        }
        t_OutResult = SocketResult::WouldBlock;
        return std::nullopt;
    }

    bool TcpListener::Wait(const std::chrono::nanoseconds t_Timeout)
    {
        return m_State != nullptr && m_State->Os.Wait(t_Timeout, WaitFor::Read);
    }

    bool TcpListener::WaitForAny(const std::chrono::nanoseconds t_Timeout,
                                 const std::span<TcpWaitItem> t_Sockets,
                                 const bool t_ForConnections)
    {
        if (m_State == nullptr)
        {
            return false;
        }

        // All sockets set the event of the listener. With an event for each, the OS can wait for 64 only. As in
        // OsSocket::Wait: clear the event, then look, then sleep
        const OsSocket& Os = m_State->Os;
        WSAResetEvent(Os.SocketEvent);
        const bool Connection = t_ForConnections && IsReady(Os.Handle, WaitFor::Read);
        bool AnyReady = Connection;
        for (TcpWaitItem& Item : t_Sockets)
        {
            TcpSocket::State* const Socket = Item.Socket->m_State.get();
            Item.IsReady = Socket != nullptr && Socket->HasNews();
            if (Socket != nullptr && !Item.IsReady)
            {
                Socket->SelectFor(Item.For, Os.SocketEvent);
                Item.IsReady = IsReady(Socket->Os.Handle, Socket->LookFor(Item.For));
            }
            AnyReady = AnyReady || Item.IsReady;
        }

        Os.Sleep(AnyReady ? std::chrono::nanoseconds(0) : t_Timeout);
        if (AnyReady)
        {
            return Connection;
        }
        for (TcpWaitItem& Item : t_Sockets)
        {
            TcpSocket::State* const Socket = Item.Socket->m_State.get();
            Item.IsReady = Socket != nullptr && IsReady(Socket->Os.Handle, Socket->LookFor(Item.For));
        }
        return t_ForConnections && IsReady(Os.Handle, WaitFor::Read);
    }

    void TcpListener::Wake()
    {
        if (m_State != nullptr)
        {
            WSASetEvent(m_State->Os.WakeEvent);
        }
    }

    NetEndpoint TcpListener::LocalEndpoint() const
    {
        return m_State != nullptr ? m_State->Os.LocalEndpoint() : NetEndpoint{};
    }

    std::vector<IpAddress> LookupHost(const StringView t_Host, String& t_OutError)
    {
        const WinsockScope Winsock;
        if (Winsock.Error() != 0)
        {
            t_OutError = ErrorText("WSAStartup", Winsock.Error());
            return {};
        }

        // HostResolver allows 253 bytes, which are at most as many UTF-16 units
        std::array<wchar_t, 256> WideHost{};
        if (MultiByteToWideChar(CP_UTF8,
                                MB_ERR_INVALID_CHARS,
                                t_Host.data(),
                                static_cast<int>(t_Host.size()),
                                WideHost.data(),
                                static_cast<int>(WideHost.size()) - 1) <= 0)
        {
            t_OutError = "the host name is not valid UTF-8";
            return {};
        }

        ADDRINFOW Hints{};
        Hints.ai_family = AF_UNSPEC;
        Hints.ai_socktype = SOCK_DGRAM;
        ADDRINFOW* List = nullptr;
        const int Error = GetAddrInfoW(WideHost.data(), nullptr, &Hints, &List);
        if (Error != 0)
        {
            t_OutError = ErrorText("the host was not found", Error);
            return {};
        }

        std::vector<IpAddress> Found;
        for (const ADDRINFOW* Item = List; Item != nullptr; Item = Item->ai_next)
        {
            if (Item->ai_family == AF_INET || Item->ai_family == AF_INET6)
            {
                sockaddr_storage Address{};
                std::memcpy(&Address, Item->ai_addr, Math::Min<std::size_t>(Item->ai_addrlen, sizeof(Address)));
                Found.push_back(FromSockaddr(Address).Address);
            }
        }
        FreeAddrInfoW(List);
        return Found;
    }
} // namespace Fling

#endif // FLING_WINDOWS
