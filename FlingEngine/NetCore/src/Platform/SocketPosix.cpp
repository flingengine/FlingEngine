#include "Platform.h"

#if FLING_LINUX

#include "HostLookup.h"
#include "MathUtils.h"
#include "TcpListener.h"
#include "TcpSocket.h"
#include "UdpSocket.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace Fling
{
    namespace
    {
        /** The datagrams of one system call. */
        constexpr std::size_t BatchSize = 64;

        String ErrorText(const StringView t_What, const int t_Error)
        {
            return String(t_What) + ": " + std::strerror(t_Error);
        }

        /** The address in the form of the socket's family, or 0 when the socket cannot reach it. */
        socklen_t ToSockaddr(const NetEndpoint& t_Endpoint, const int t_Family, sockaddr_storage& t_Out)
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
        struct alignas(cmsghdr) LocalMemory
        {
            std::array<char, CMSG_SPACE(sizeof(in6_pktinfo)) + CMSG_SPACE(sizeof(in_pktinfo))> Bytes;
        };

        /** Asks the OS for the local address of each datagram. */
        bool AskForLocal(const int t_Handle, const int t_Family)
        {
            const int On = 1;
            return t_Family == AF_INET6 ? setsockopt(t_Handle, IPPROTO_IPV6, IPV6_RECVPKTINFO, &On, sizeof(On)) == 0
                                        : setsockopt(t_Handle, IPPROTO_IP, IP_PKTINFO, &On, sizeof(On)) == 0;
        }

        /** Any when the OS did not say. */
        IpAddress ReadLocal(msghdr& t_Message)
        {
            IpAddress Result = IpAddress::Any();
            for (cmsghdr* Part = CMSG_FIRSTHDR(&t_Message); Part != nullptr; Part = CMSG_NXTHDR(&t_Message, Part))
            {
                if (Part->cmsg_level == IPPROTO_IPV6 && Part->cmsg_type == IPV6_PKTINFO)
                {
                    in6_pktinfo Info;
                    std::memcpy(&Info, CMSG_DATA(Part), sizeof(Info));
                    std::memcpy(Result.Bytes.data(), &Info.ipi6_addr, 16);
                }
                else if (Part->cmsg_level == IPPROTO_IP && Part->cmsg_type == IP_PKTINFO)
                {
                    in_pktinfo Info;
                    std::memcpy(&Info, CMSG_DATA(Part), sizeof(Info));
                    Result = IpAddress::FromV4(0, 0, 0, 0);
                    std::memcpy(Result.Bytes.data() + 12, &Info.ipi_spec_dst, 4);
                }
            }
            return Result;
        }

        /** Makes the OS send from this address. An IPv6 socket takes an IPv4 address in its IPv6 form. */
        void WriteLocal(const IpAddress& t_Local, const int t_Family, LocalMemory& t_Memory, msghdr& t_Out)
        {
            if (t_Local == IpAddress::Any() || (t_Family == AF_INET && !t_Local.IsV4()))
            {
                return;
            }
            t_Memory.Bytes.fill(0);
            t_Out.msg_control = t_Memory.Bytes.data();
            t_Out.msg_controllen = t_Memory.Bytes.size();
            cmsghdr* const Part = CMSG_FIRSTHDR(&t_Out);
            if (t_Family == AF_INET6)
            {
                in6_pktinfo Info{};
                std::memcpy(&Info.ipi6_addr, t_Local.Bytes.data(), 16);
                Part->cmsg_level = IPPROTO_IPV6;
                Part->cmsg_type = IPV6_PKTINFO;
                Part->cmsg_len = CMSG_LEN(sizeof(Info));
                std::memcpy(CMSG_DATA(Part), &Info, sizeof(Info));
                t_Out.msg_controllen = CMSG_SPACE(sizeof(Info));
            }
            else
            {
                in_pktinfo Info{};
                std::memcpy(&Info.ipi_spec_dst, t_Local.Bytes.data() + 12, 4);
                Part->cmsg_level = IPPROTO_IP;
                Part->cmsg_type = IP_PKTINFO;
                Part->cmsg_len = CMSG_LEN(sizeof(Info));
                std::memcpy(CMSG_DATA(Part), &Info, sizeof(Info));
                t_Out.msg_controllen = CMSG_SPACE(sizeof(Info));
            }
        }

        SocketResult SendError(const int t_Error)
        {
            switch (t_Error)
            {
            case EAGAIN:
#if EWOULDBLOCK != EAGAIN
            case EWOULDBLOCK:
#endif
            case ENOBUFS:
            case ENOMEM:
                return SocketResult::WouldBlock;
            case EMSGSIZE:
                return SocketResult::TooBig;
            case EHOSTUNREACH:
            case EHOSTDOWN:
            case ENETUNREACH:
            case ENETDOWN:
            case EADDRNOTAVAIL:
            case EAFNOSUPPORT:
            case ECONNREFUSED:
            case EACCES:
            case EPERM:
            case EINVAL:
                return SocketResult::Unreachable;
            default:
                return SocketResult::Failed;
            }
        }

        /** Opens and binds a socket of one family. -1, and the error in t_OutError, when that fails. */
        int OpenFamily(const int t_Family, const int t_Type, const NetEndpoint& t_Local, int& t_OutError)
        {
            const int Handle = socket(t_Family, t_Type | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
            if (Handle < 0)
            {
                t_OutError = errno;
                return -1;
            }

            sockaddr_storage Address;
            const socklen_t Length = ToSockaddr(t_Local, t_Family, Address);
            const int Off = 0;
            const int On = 1;
            // For TCP, reuse only means that old connections of a closed listener do not keep its port for a minute
            const bool Ready =
                (t_Family != AF_INET6 || setsockopt(Handle, IPPROTO_IPV6, IPV6_V6ONLY, &Off, sizeof(Off)) == 0) &&
                (t_Type != SOCK_STREAM || setsockopt(Handle, SOL_SOCKET, SO_REUSEADDR, &On, sizeof(On)) == 0);
            if (!Ready || bind(Handle, reinterpret_cast<const sockaddr*>(&Address), Length) != 0)
            {
                t_OutError = errno;
                close(Handle);
                return -1;
            }
            return Handle;
        }

        /** Sleeps until one of the events, or the end of the time. False when nothing happened. */
        bool Poll(const std::span<pollfd> t_Handles, const std::chrono::nanoseconds t_Timeout)
        {
            constexpr int64 SecondNs = 1'000'000'000;
            const int64 Nanoseconds = Math::Clamp<int64>(t_Timeout.count(), 0, 3600 * SecondNs);
            timespec Timeout{};
            Timeout.tv_sec = static_cast<time_t>(Nanoseconds / SecondNs);
            Timeout.tv_nsec = static_cast<long>(Nanoseconds % SecondNs);
            return ppoll(t_Handles.data(), t_Handles.size(), &Timeout, nullptr) > 0;
        }

        /** A socket and what wakes its Wait. Closes both. */
        struct OsSocket
        {
            int Handle = -1;
            int WakeHandle = -1;
            int Family = AF_UNSPEC;

            OsSocket() = default;
            OsSocket(const OsSocket&) = delete;
            OsSocket& operator=(const OsSocket&) = delete;

            ~OsSocket()
            {
                if (Handle >= 0)
                {
                    close(Handle);
                }
                if (WakeHandle >= 0)
                {
                    close(WakeHandle);
                }
            }

            bool MakeWake(String& t_OutError)
            {
                WakeHandle = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
                if (WakeHandle < 0)
                {
                    t_OutError = ErrorText("eventfd", errno);
                    return false;
                }
                return true;
            }

            /** Opens and binds it. IpAddress::Any serves both families, or IPv4 on a machine with no IPv6. */
            bool OpenBound(const int t_Type, const NetEndpoint& t_Local, const StringView t_What, String& t_OutError)
            {
                int Error = 0;
                Family = t_Local.Address.IsV4() ? AF_INET : AF_INET6;
                Handle = OpenFamily(Family, t_Type, t_Local, Error);

                // No IPv6 on this machine. Another error, such as a port in use, is one that the caller must see
                const bool NoV6 = Error == EAFNOSUPPORT || Error == EADDRNOTAVAIL || Error == EPROTONOSUPPORT;
                if (Handle < 0 && NoV6 && t_Local.Address == IpAddress::Any())
                {
                    Family = AF_INET;
                    Handle = OpenFamily(AF_INET, t_Type, t_Local, Error);
                }
                if (Handle < 0)
                {
                    t_OutError = ErrorText(String(t_What) + " on " + t_Local.ToString(), Error);
                    return false;
                }
                return MakeWake(t_OutError);
            }

            /** Sleeps until one of the events (POLLIN, POLLOUT) or an error, a wake, or the end of the time. */
            bool Wait(const std::chrono::nanoseconds t_Timeout, const short t_Events) const
            {
                std::array<pollfd, 2> Handles{};
                Handles[0] = {Handle, t_Events, 0};
                Handles[1] = {WakeHandle, POLLIN, 0};
                if (!Poll(Handles, t_Timeout))
                {
                    return false;
                }
                if (Handles[1].revents != 0)
                {
                    ClearWake();
                }
                return Handles[0].revents != 0;
            }

            void ClearWake() const
            {
                eventfd_t Ignored = 0;
                eventfd_read(WakeHandle, &Ignored);
            }

            NetEndpoint LocalEndpoint() const
            {
                sockaddr_storage Address{};
                socklen_t Length = sizeof(Address);
                if (getsockname(Handle, reinterpret_cast<sockaddr*>(&Address), &Length) != 0)
                {
                    return {};
                }
                return FromSockaddr(Address);
            }
        };

        void SetTcpOptions(const int t_Handle)
        {
            const int On = 1;
            // Urgent bytes are normal bytes of the stream. Else the OS takes them out of it
            setsockopt(t_Handle, SOL_SOCKET, SO_OOBINLINE, &On, sizeof(On));
            // Send gives small messages to the network at once. The OS would hold them to fill a segment
            setsockopt(t_Handle, IPPROTO_TCP, TCP_NODELAY, &On, sizeof(On));
        }

        SocketResult ConnectError(const int t_Error)
        {
            if (t_Error == ETIMEDOUT)
            {
                return SocketResult::Unreachable;
            }
            // WouldBlock would mean that it still connects
            const SocketResult Result = SendError(t_Error);
            return Result == SocketResult::Unreachable ? Result : SocketResult::Failed;
        }
    } // namespace

    struct UdpSocket::State
    {
        OsSocket Os;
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
        if (!Made->Os.OpenBound(SOCK_DGRAM, t_Desc.Local, "could not open a UDP socket", t_OutError))
        {
            return std::nullopt;
        }

        // Do not split a datagram on the way: one that is too big for the network of this machine fails with TooBig.
        // Not IP_PMTUDISC_DO: that believes every message about a smaller limit, and anyone can send a false one. The
        // IPv4 option also holds for the IPv4 traffic of an IPv6 socket.
        const int Discover = IP_PMTUDISC_PROBE;
        const int DiscoverV6 = IPV6_PMTUDISC_PROBE;
        if (setsockopt(Made->Os.Handle, IPPROTO_IP, IP_MTU_DISCOVER, &Discover, sizeof(Discover)) != 0 ||
            (Made->Os.Family == AF_INET6 &&
             setsockopt(Made->Os.Handle, IPPROTO_IPV6, IPV6_MTU_DISCOVER, &DiscoverV6, sizeof(DiscoverV6)) != 0))
        {
            t_OutError = ErrorText("could not set \"don't fragment\"", errno);
            return std::nullopt;
        }
        if (!AskForLocal(Made->Os.Handle, Made->Os.Family))
        {
            t_OutError = ErrorText("could not ask for the local address of each datagram", errno);
            return std::nullopt;
        }

        // The OS gives what it allows. A smaller buffer is not an error
        constexpr uint32 MaxBuffer = 1u << 30;
        const int SendBytes = static_cast<int>(Math::Min(t_Desc.SendBufferBytes, MaxBuffer));
        const int ReceiveBytes = static_cast<int>(Math::Min(t_Desc.ReceiveBufferBytes, MaxBuffer));
        setsockopt(Made->Os.Handle, SOL_SOCKET, SO_SNDBUF, &SendBytes, sizeof(SendBytes));
        setsockopt(Made->Os.Handle, SOL_SOCKET, SO_RCVBUF, &ReceiveBytes, sizeof(ReceiveBytes));
        return UdpSocket(std::move(Made));
    }

    uint32 UdpSocket::Send(const std::span<const Datagram> t_Datagrams, SocketResult& t_OutResult)
    {
        if (m_State == nullptr)
        {
            t_OutResult = SocketResult::Closed;
            return 0;
        }

        std::size_t Sent = 0;
        while (Sent < t_Datagrams.size())
        {
            // Not cleared here: most calls send only one
            std::array<mmsghdr, BatchSize> Messages;
            std::array<iovec, BatchSize> Buffers;
            std::array<sockaddr_storage, BatchSize> Addresses;
            std::array<LocalMemory, BatchSize> Locals;

            // Up to the first that this socket cannot send to
            const std::size_t Wanted = Math::Min(t_Datagrams.size() - Sent, BatchSize);
            std::size_t Count = 0;
            for (; Count < Wanted; ++Count)
            {
                const Datagram& Item = t_Datagrams[Sent + Count];
                const socklen_t Length = ToSockaddr(Item.Remote, m_State->Os.Family, Addresses[Count]);
                if (Length == 0 || Item.Remote.Port == 0)
                {
                    break;
                }
                Buffers[Count] = {Item.Bytes.data(), Item.Bytes.size()};
                Messages[Count] = {};
                Messages[Count].msg_hdr.msg_name = &Addresses[Count];
                Messages[Count].msg_hdr.msg_namelen = Length;
                Messages[Count].msg_hdr.msg_iov = &Buffers[Count];
                Messages[Count].msg_hdr.msg_iovlen = 1;
                WriteLocal(Item.Local, m_State->Os.Family, Locals[Count], Messages[Count].msg_hdr);
            }
            if (Count == 0)
            {
                t_OutResult = SocketResult::Unreachable;
                return static_cast<uint32>(Sent);
            }

            const int Taken = sendmmsg(m_State->Os.Handle, Messages.data(), static_cast<unsigned int>(Count), 0);
            if (Taken > 0)
            {
                // When it is fewer than Count, the next call gives the error of the one that failed
                Sent += static_cast<std::size_t>(Taken);
            }
            else if (errno != EINTR)
            {
                t_OutResult = SendError(errno);
                return static_cast<uint32>(Sent);
            }
        }
        t_OutResult = SocketResult::Ok;
        return static_cast<uint32>(Sent);
    }

    uint32 UdpSocket::Receive(const std::span<Datagram> t_Datagrams, SocketResult& t_OutResult)
    {
        if (m_State == nullptr)
        {
            t_OutResult = SocketResult::Closed;
            return 0;
        }

        std::size_t Received = 0;
        t_OutResult = SocketResult::WouldBlock;
        while (Received < t_Datagrams.size())
        {
            std::array<mmsghdr, BatchSize> Messages;
            std::array<iovec, BatchSize> Buffers;
            std::array<sockaddr_storage, BatchSize> Addresses;
            std::array<LocalMemory, BatchSize> Locals;
            const std::size_t Count = Math::Min(t_Datagrams.size() - Received, BatchSize);
            for (std::size_t Index = 0; Index < Count; ++Index)
            {
                const std::span<uint8> Bytes = t_Datagrams[Received + Index].Bytes;
                Buffers[Index] = {Bytes.data(), Bytes.size()};
                Messages[Index] = {};
                Messages[Index].msg_hdr.msg_name = &Addresses[Index];
                Messages[Index].msg_hdr.msg_namelen = sizeof(sockaddr_storage);
                Messages[Index].msg_hdr.msg_iov = &Buffers[Index];
                Messages[Index].msg_hdr.msg_iovlen = 1;
                Messages[Index].msg_hdr.msg_control = Locals[Index].Bytes.data();
                Messages[Index].msg_hdr.msg_controllen = Locals[Index].Bytes.size();
            }

            const int Taken =
                recvmmsg(m_State->Os.Handle, Messages.data(), static_cast<unsigned int>(Count), 0, nullptr);
            if (Taken <= 0)
            {
                if (Taken < 0 && errno == EINTR)
                {
                    continue;
                }
                if (Taken < 0 && errno != EAGAIN && errno != EWOULDBLOCK)
                {
                    t_OutResult = SocketResult::Failed;
                }
                break;
            }

            for (std::size_t Index = 0; Index < static_cast<std::size_t>(Taken); ++Index)
            {
                Datagram& Item = t_Datagrams[Received + Index];
                const bool Cut = (Messages[Index].msg_hdr.msg_flags & MSG_TRUNC) != 0;
                Item.Remote = FromSockaddr(Addresses[Index]);
                Item.Local = ReadLocal(Messages[Index].msg_hdr);
                Item.Bytes = Item.Bytes.first(Cut ? 0 : Messages[Index].msg_len);
            }
            Received += static_cast<std::size_t>(Taken);
            if (static_cast<std::size_t>(Taken) < Count)
            {
                break;
            }
        }
        if (Received > 0)
        {
            t_OutResult = SocketResult::Ok;
        }
        return static_cast<uint32>(Received);
    }

    bool UdpSocket::Wait(const std::chrono::nanoseconds t_Timeout)
    {
        return m_State != nullptr && m_State->Os.Wait(t_Timeout, POLLIN);
    }

    void UdpSocket::Wake()
    {
        if (m_State != nullptr)
        {
            eventfd_write(m_State->Os.WakeHandle, 1);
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
        /** FinishSending was called while it connected. */
        bool FinishWhenConnected = false;

        void UpdateConnect()
        {
            pollfd Item{Os.Handle, POLLOUT, 0};
            if (Connection != SocketResult::WouldBlock || poll(&Item, 1, 0) <= 0)
            {
                return;
            }
            ConnectNews = true;
            int Code = 0;
            socklen_t Length = sizeof(Code);
            if (getsockopt(Os.Handle, SOL_SOCKET, SO_ERROR, &Code, &Length) != 0)
            {
                Code = errno;
            }
            if (Code != 0)
            {
                Connection = ConnectError(Code);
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
                    shutdown(Os.Handle, SHUT_WR);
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

        /** What to poll for. */
        short EventsFor(const TcpWait t_For) const
        {
            if (Connection == SocketResult::WouldBlock)
            {
                return POLLOUT;
            }
            return t_For == TcpWait::Receive ? POLLIN : t_For == TcpWait::Send ? POLLOUT : POLLIN | POLLOUT;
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
        Made->Remote = t_Remote;
        Made->Os.Family = t_Remote.Address.IsV4() ? AF_INET : AF_INET6;
        Made->Os.Handle = socket(Made->Os.Family, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (Made->Os.Handle < 0)
        {
            t_OutError = ErrorText("could not open a TCP socket", errno);
            return std::nullopt;
        }
        if (!Made->Os.MakeWake(t_OutError))
        {
            return std::nullopt;
        }
        SetTcpOptions(Made->Os.Handle);

        sockaddr_storage Address;
        const socklen_t Length = ToSockaddr(t_Remote, Made->Os.Family, Address);
        // After EINTR the OS goes on with the connection too
        if (connect(Made->Os.Handle, reinterpret_cast<const sockaddr*>(&Address), Length) != 0 &&
            errno != EINPROGRESS && errno != EINTR)
        {
            t_OutError = ErrorText("could not connect to " + t_Remote.ToString(), errno);
            return std::nullopt;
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

        std::size_t Sent = 0;
        while (Sent < t_Bytes.size())
        {
            // Without MSG_NOSIGNAL, a connection that the other side closed ends the process with SIGPIPE
            const std::span<const uint8> Rest = t_Bytes.subspan(Sent);
            const ssize_t Taken = send(m_State->Os.Handle, Rest.data(), Rest.size(), MSG_NOSIGNAL);
            if (Taken > 0)
            {
                Sent += static_cast<std::size_t>(Taken);
            }
            else if (Taken == 0 || errno != EINTR)
            {
                const bool Full = Taken == 0 || errno == EAGAIN || errno == EWOULDBLOCK;
                t_OutResult = Full ? SocketResult::WouldBlock : SocketResult::Failed;
                // EPIPE is about sending only: after FinishSending, or after the other side finished and left
                m_State->Broken = m_State->Broken || (!Full && errno != EPIPE);
                break;
            }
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

        ssize_t Got = 0;
        do
        {
            Got = recv(m_State->Os.Handle, t_Buffer.data(), t_Buffer.size(), 0);
        } while (Got < 0 && errno == EINTR);
        if (Got > 0)
        {
            return static_cast<std::size_t>(Got);
        }
        const bool Nothing = Got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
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
            shutdown(m_State->Os.Handle, SHUT_WR);
        }
    }

    bool TcpSocket::Wait(const std::chrono::nanoseconds t_Timeout, const TcpWait t_For)
    {
        if (m_State == nullptr)
        {
            return false;
        }
        return m_State->HasNews() || m_State->Os.Wait(t_Timeout, m_State->EventsFor(t_For));
    }

    void TcpSocket::Wake()
    {
        if (m_State != nullptr)
        {
            eventfd_write(m_State->Os.WakeHandle, 1);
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
        if (!Made->Os.OpenBound(SOCK_STREAM, t_Desc.Local, "could not open a TCP listener", t_OutError))
        {
            return std::nullopt;
        }
        if (listen(Made->Os.Handle, static_cast<int>(Math::Clamp<uint32>(t_Desc.Backlog, 1, SOMAXCONN))) != 0)
        {
            t_OutError = ErrorText("could not listen on " + t_Desc.Local.ToString(), errno);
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
            socklen_t Length = sizeof(Address);
            const int Handle = accept4(
                m_State->Os.Handle, reinterpret_cast<sockaddr*>(&Address), &Length, SOCK_CLOEXEC | SOCK_NONBLOCK);
            if (Handle >= 0)
            {
                auto Made = std::make_unique<TcpSocket::State>();
                Made->Os.Handle = Handle;
                String Error;
                if (!Made->Os.MakeWake(Error))
                {
                    t_OutResult = SocketResult::Failed;
                    return std::nullopt;
                }
                Made->Os.Family = m_State->Os.Family;
                Made->Remote = FromSockaddr(Address);
                Made->Connection = SocketResult::Ok;
                SetTcpOptions(Made->Os.Handle);
                t_OutResult = SocketResult::Ok;
                return TcpSocket(std::move(Made));
            }
            switch (errno)
            {
            case EAGAIN:
#if EWOULDBLOCK != EAGAIN
            case EWOULDBLOCK:
#endif
                t_OutResult = SocketResult::WouldBlock;
                return std::nullopt;
            // Linux also gives the errors of a connection that broke while it waited here
            case EINTR:
            case ECONNABORTED:
            case EPROTO:
            case ENOPROTOOPT:
            case EOPNOTSUPP:
            case ENETDOWN:
            case ENETUNREACH:
            case EHOSTDOWN:
            case EHOSTUNREACH:
            case ENONET:
                break;
            default:
                t_OutResult = SocketResult::Failed;
                return std::nullopt;
            }
        }
        t_OutResult = SocketResult::WouldBlock;
        return std::nullopt;
    }

    bool TcpListener::Wait(const std::chrono::nanoseconds t_Timeout)
    {
        return m_State != nullptr && m_State->Os.Wait(t_Timeout, POLLIN);
    }

    bool TcpListener::WaitForAny(const std::chrono::nanoseconds t_Timeout,
                                 const std::span<TcpWaitItem> t_Sockets,
                                 const bool t_ForConnections)
    {
        if (m_State == nullptr)
        {
            return false;
        }

        // The wake, the listener, then the sockets. ppoll skips a handle of -1
        std::vector<pollfd> Handles;
        Handles.reserve(t_Sockets.size() + 2);
        Handles.push_back({m_State->Os.WakeHandle, POLLIN, 0});
        Handles.push_back({t_ForConnections ? m_State->Os.Handle : -1, POLLIN, 0});
        bool AnyNews = false;
        for (TcpWaitItem& Item : t_Sockets)
        {
            TcpSocket::State* const Socket = Item.Socket->m_State.get();
            Item.IsReady = Socket != nullptr && Socket->HasNews();
            AnyNews = AnyNews || Item.IsReady;
            Handles.push_back({Socket != nullptr ? Socket->Os.Handle : -1,
                               Socket != nullptr ? Socket->EventsFor(Item.For) : short{0},
                               0});
        }

        if (!Poll(Handles, AnyNews ? std::chrono::nanoseconds(0) : t_Timeout))
        {
            return false;
        }
        if (Handles[0].revents != 0)
        {
            m_State->Os.ClearWake();
        }
        for (std::size_t i = 0; i < t_Sockets.size(); ++i)
        {
            t_Sockets[i].IsReady = t_Sockets[i].IsReady || Handles[i + 2].revents != 0;
        }
        return Handles[1].revents != 0;
    }

    void TcpListener::Wake()
    {
        if (m_State != nullptr)
        {
            eventfd_write(m_State->Os.WakeHandle, 1);
        }
    }

    NetEndpoint TcpListener::LocalEndpoint() const
    {
        return m_State != nullptr ? m_State->Os.LocalEndpoint() : NetEndpoint{};
    }

    std::vector<IpAddress> LookupHost(const StringView t_Host, String& t_OutError)
    {
        addrinfo Hints{};
        Hints.ai_family = AF_UNSPEC;
        Hints.ai_socktype = SOCK_DGRAM;
        addrinfo* List = nullptr;
        const int Error = getaddrinfo(String(t_Host).c_str(), nullptr, &Hints, &List);
        if (Error != 0)
        {
            t_OutError = Error == EAI_SYSTEM ? std::strerror(errno) : gai_strerror(Error);
            return {};
        }

        std::vector<IpAddress> Found;
        for (const addrinfo* Item = List; Item != nullptr; Item = Item->ai_next)
        {
            if (Item->ai_family == AF_INET || Item->ai_family == AF_INET6)
            {
                sockaddr_storage Address{};
                std::memcpy(&Address, Item->ai_addr, Math::Min<std::size_t>(Item->ai_addrlen, sizeof(Address)));
                Found.push_back(FromSockaddr(Address).Address);
            }
        }
        freeaddrinfo(List);
        return Found;
    }
} // namespace Fling

#endif // FLING_LINUX
