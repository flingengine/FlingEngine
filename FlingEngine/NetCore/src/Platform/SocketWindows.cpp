#include "Platform.h"

#if FLING_WINDOWS

#include "HostLookup.h"
#include "MathUtils.h"
#include "UdpSocket.h"

// Not alphabetical: winsock2.h must come before ws2tcpip.h
// clang-format off
#include <winsock2.h>
#include <ws2tcpip.h>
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
        SOCKET OpenFamily(const int t_Family, const NetEndpoint& t_Local, int& t_OutError)
        {
            const SOCKET Handle = WSASocketW(
                t_Family, SOCK_DGRAM, IPPROTO_UDP, nullptr, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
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
    } // namespace

    struct UdpSocket::State
    {
        WinsockScope Winsock;
        SOCKET Handle = INVALID_SOCKET;
        WSAEVENT ReadEvent = WSA_INVALID_EVENT;
        WSAEVENT WakeEvent = WSA_INVALID_EVENT;
        int Family = AF_UNSPEC;

        State() = default;
        State(const State&) = delete;
        State& operator=(const State&) = delete;

        ~State()
        {
            if (Handle != INVALID_SOCKET)
            {
                closesocket(Handle);
            }
            if (ReadEvent != WSA_INVALID_EVENT)
            {
                WSACloseEvent(ReadEvent);
            }
            if (WakeEvent != WSA_INVALID_EVENT)
            {
                WSACloseEvent(WakeEvent);
            }
        }

        /** True when a receive would give something now. */
        bool IsReadable() const
        {
            fd_set Read;
            FD_ZERO(&Read);
            FD_SET(Handle, &Read);
            const timeval NoWait{};
            return select(0, &Read, nullptr, nullptr, &NoWait) > 0;
        }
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
        if (Made->Winsock.Error() != 0)
        {
            t_OutError = ErrorText("WSAStartup", Made->Winsock.Error());
            return std::nullopt;
        }

        int Error = 0;
        Made->Family = t_Desc.Local.Address.IsV4() ? AF_INET : AF_INET6;
        Made->Handle = OpenFamily(Made->Family, t_Desc.Local, Error);

        // No IPv6 on this machine. Another error, such as a port in use, is one that the caller must see
        const bool NoV6 = Error == WSAEAFNOSUPPORT || Error == WSAEADDRNOTAVAIL || Error == WSAEPROTONOSUPPORT;
        if (Made->Handle == INVALID_SOCKET && NoV6 && t_Desc.Local.Address == IpAddress::Any())
        {
            Made->Family = AF_INET;
            Made->Handle = OpenFamily(AF_INET, t_Desc.Local, Error);
        }
        if (Made->Handle == INVALID_SOCKET)
        {
            t_OutError = ErrorText("could not open a UDP socket on " + t_Desc.Local.ToString(), Error);
            return std::nullopt;
        }

        // WSAEventSelect also makes the socket non-blocking
        Made->ReadEvent = WSACreateEvent();
        Made->WakeEvent = WSACreateEvent();
        if (Made->ReadEvent == WSA_INVALID_EVENT || Made->WakeEvent == WSA_INVALID_EVENT ||
            WSAEventSelect(Made->Handle, Made->ReadEvent, FD_READ) != 0)
        {
            t_OutError = ErrorText("could not make the events of a UDP socket", WSAGetLastError());
            return std::nullopt;
        }

        // Else the next receive fails when an earlier datagram went to a port or a host that is gone. Receive also
        // skips these errors, so an OS that does not know the option is not a problem.
        BOOL Report = FALSE;
        DWORD Written = 0;
        WSAIoctl(Made->Handle, UdpConnReset, &Report, sizeof(Report), nullptr, 0, &Written, nullptr, nullptr);
        WSAIoctl(Made->Handle, UdpNetReset, &Report, sizeof(Report), nullptr, 0, &Written, nullptr, nullptr);

        // Do not split a datagram on the way: one that is too big fails with TooBig. The IPv4 option also holds for the
        // IPv4 traffic of an IPv6 socket, and Windows can refuse it there when the machine has no IPv4.
        const bool V4Set = SetOption(Made->Handle, IPPROTO_IP, IP_DONTFRAGMENT, 1) == 0;
        const bool V6Set = Made->Family == AF_INET6 && SetOption(Made->Handle, IPPROTO_IPV6, IPV6_DONTFRAG, 1) == 0;
        if (!V4Set && !V6Set)
        {
            t_OutError = ErrorText("could not set \"don't fragment\"", WSAGetLastError());
            return std::nullopt;
        }

        // The OS gives what it allows. A smaller buffer is not an error
        constexpr uint32 MaxBuffer = 1u << 30;
        SetOption(Made->Handle, SOL_SOCKET, SO_SNDBUF, Math::Min(t_Desc.SendBufferBytes, MaxBuffer));
        SetOption(Made->Handle, SOL_SOCKET, SO_RCVBUF, Math::Min(t_Desc.ReceiveBufferBytes, MaxBuffer));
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
            const int Length = ToSockaddr(Item.Remote, m_State->Family, Address);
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
            const char Nothing = 0;
            if (sendto(m_State->Handle,
                       Item.Bytes.empty() ? &Nothing : reinterpret_cast<const char*>(Item.Bytes.data()),
                       static_cast<int>(Item.Bytes.size()),
                       0,
                       reinterpret_cast<const sockaddr*>(&Address),
                       Length) == SOCKET_ERROR)
            {
                t_OutResult = SendError(WSAGetLastError());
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
            const int Bytes = recvfrom(m_State->Handle,
                                       Size > 0 ? reinterpret_cast<char*>(Item.Bytes.data()) : &Nothing,
                                       Size,
                                       0,
                                       reinterpret_cast<sockaddr*>(&Address),
                                       &Length);
            const int Error = Bytes == SOCKET_ERROR ? WSAGetLastError() : 0;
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
        if (m_State == nullptr)
        {
            return false;
        }

        // The event is set once for each receive, not for as long as there is data. So clear it, then look: what
        // arrives after the look sets it again, or was there for the look to see.
        WSAResetEvent(m_State->ReadEvent);
        const bool Readable = m_State->IsReadable();

        // Rounded up to milliseconds, so a short wait does not become a spin
        constexpr int64 MsNs = 1'000'000;
        const int64 Nanoseconds = Math::Clamp<int64>(t_Timeout.count(), 0, 3'600'000 * MsNs);
        const DWORD Milliseconds = Readable ? 0 : static_cast<DWORD>((Nanoseconds + MsNs - 1) / MsNs);
        const std::array<WSAEVENT, 2> Events = {m_State->WakeEvent, m_State->ReadEvent};
        const DWORD Result = WSAWaitForMultipleEvents(2, Events.data(), FALSE, Milliseconds, FALSE);
        if (Result == WSA_WAIT_EVENT_0)
        {
            WSAResetEvent(m_State->WakeEvent);
        }
        return Readable || m_State->IsReadable();
    }

    void UdpSocket::Wake()
    {
        if (m_State != nullptr)
        {
            WSASetEvent(m_State->WakeEvent);
        }
    }

    NetEndpoint UdpSocket::LocalEndpoint() const
    {
        sockaddr_storage Address{};
        int Length = sizeof(Address);
        if (m_State == nullptr || getsockname(m_State->Handle, reinterpret_cast<sockaddr*>(&Address), &Length) != 0)
        {
            return {};
        }
        return FromSockaddr(Address);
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
