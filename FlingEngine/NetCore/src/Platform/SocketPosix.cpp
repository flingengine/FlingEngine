#include "Platform.h"

#if FLING_LINUX

#include "HostLookup.h"
#include "MathUtils.h"
#include "UdpSocket.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

namespace Fling
{
    namespace
    {
        /** The datagrams of one system call. */
        constexpr std::size_t BatchSize = 64;

        String ErrorText(const char* t_What, const int t_Error)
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
        int OpenFamily(const int t_Family, const NetEndpoint& t_Local, int& t_OutError)
        {
            const int Handle = socket(t_Family, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, IPPROTO_UDP);
            if (Handle < 0)
            {
                t_OutError = errno;
                return -1;
            }

            sockaddr_storage Address;
            const socklen_t Length = ToSockaddr(t_Local, t_Family, Address);
            const int Off = 0;
            const bool Ready =
                t_Family != AF_INET6 || setsockopt(Handle, IPPROTO_IPV6, IPV6_V6ONLY, &Off, sizeof(Off)) == 0;
            if (!Ready || bind(Handle, reinterpret_cast<const sockaddr*>(&Address), Length) != 0)
            {
                t_OutError = errno;
                close(Handle);
                return -1;
            }
            return Handle;
        }
    } // namespace

    struct UdpSocket::State
    {
        int Handle = -1;
        int WakeHandle = -1;
        int Family = AF_UNSPEC;

        State() = default;
        State(const State&) = delete;
        State& operator=(const State&) = delete;

        ~State()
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
        int Error = 0;
        Made->Family = t_Desc.Local.Address.IsV4() ? AF_INET : AF_INET6;
        Made->Handle = OpenFamily(Made->Family, t_Desc.Local, Error);

        // No IPv6 on this machine. Another error, such as a port in use, is one that the caller must see
        const bool NoV6 = Error == EAFNOSUPPORT || Error == EADDRNOTAVAIL || Error == EPROTONOSUPPORT;
        if (Made->Handle < 0 && NoV6 && t_Desc.Local.Address == IpAddress::Any())
        {
            Made->Family = AF_INET;
            Made->Handle = OpenFamily(AF_INET, t_Desc.Local, Error);
        }
        if (Made->Handle < 0)
        {
            t_OutError = ErrorText(("could not open a UDP socket on " + t_Desc.Local.ToString()).c_str(), Error);
            return std::nullopt;
        }

        Made->WakeHandle = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        if (Made->WakeHandle < 0)
        {
            t_OutError = ErrorText("eventfd", errno);
            return std::nullopt;
        }

        // Do not split a datagram on the way: one that is too big fails with TooBig. The IPv4 option also holds for the
        // IPv4 traffic of an IPv6 socket.
        const int Discover = IP_PMTUDISC_DO;
        const int DiscoverV6 = IPV6_PMTUDISC_DO;
        if (setsockopt(Made->Handle, IPPROTO_IP, IP_MTU_DISCOVER, &Discover, sizeof(Discover)) != 0 ||
            (Made->Family == AF_INET6 &&
             setsockopt(Made->Handle, IPPROTO_IPV6, IPV6_MTU_DISCOVER, &DiscoverV6, sizeof(DiscoverV6)) != 0))
        {
            t_OutError = ErrorText("could not set \"don't fragment\"", errno);
            return std::nullopt;
        }

        // The OS gives what it allows. A smaller buffer is not an error
        constexpr uint32 MaxBuffer = 1u << 30;
        const int SendBytes = static_cast<int>(Math::Min(t_Desc.SendBufferBytes, MaxBuffer));
        const int ReceiveBytes = static_cast<int>(Math::Min(t_Desc.ReceiveBufferBytes, MaxBuffer));
        setsockopt(Made->Handle, SOL_SOCKET, SO_SNDBUF, &SendBytes, sizeof(SendBytes));
        setsockopt(Made->Handle, SOL_SOCKET, SO_RCVBUF, &ReceiveBytes, sizeof(ReceiveBytes));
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
            std::array<mmsghdr, BatchSize> Messages{};
            std::array<iovec, BatchSize> Buffers{};
            std::array<sockaddr_storage, BatchSize> Addresses;

            // Up to the first that this socket cannot send to
            const std::size_t Wanted = Math::Min(t_Datagrams.size() - Sent, BatchSize);
            std::size_t Count = 0;
            for (; Count < Wanted; ++Count)
            {
                const Datagram& Item = t_Datagrams[Sent + Count];
                const socklen_t Length = ToSockaddr(Item.Remote, m_State->Family, Addresses[Count]);
                if (Length == 0 || Item.Remote.Port == 0)
                {
                    break;
                }
                Buffers[Count] = {Item.Bytes.data(), Item.Bytes.size()};
                Messages[Count].msg_hdr.msg_name = &Addresses[Count];
                Messages[Count].msg_hdr.msg_namelen = Length;
                Messages[Count].msg_hdr.msg_iov = &Buffers[Count];
                Messages[Count].msg_hdr.msg_iovlen = 1;
            }
            if (Count == 0)
            {
                t_OutResult = SocketResult::Unreachable;
                return static_cast<uint32>(Sent);
            }

            const int Taken = sendmmsg(m_State->Handle, Messages.data(), static_cast<unsigned int>(Count), 0);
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
            std::array<mmsghdr, BatchSize> Messages{};
            std::array<iovec, BatchSize> Buffers{};
            std::array<sockaddr_storage, BatchSize> Addresses;
            const std::size_t Count = Math::Min(t_Datagrams.size() - Received, BatchSize);
            for (std::size_t Index = 0; Index < Count; ++Index)
            {
                const std::span<uint8> Bytes = t_Datagrams[Received + Index].Bytes;
                Buffers[Index] = {Bytes.data(), Bytes.size()};
                Messages[Index].msg_hdr.msg_name = &Addresses[Index];
                Messages[Index].msg_hdr.msg_namelen = sizeof(sockaddr_storage);
                Messages[Index].msg_hdr.msg_iov = &Buffers[Index];
                Messages[Index].msg_hdr.msg_iovlen = 1;
            }

            const int Taken = recvmmsg(m_State->Handle, Messages.data(), static_cast<unsigned int>(Count), 0, nullptr);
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
        if (m_State == nullptr)
        {
            return false;
        }
        constexpr int64 SecondNs = 1'000'000'000;
        const int64 Nanoseconds = Math::Clamp<int64>(t_Timeout.count(), 0, 3600 * SecondNs);
        timespec Timeout{};
        Timeout.tv_sec = static_cast<time_t>(Nanoseconds / SecondNs);
        Timeout.tv_nsec = static_cast<long>(Nanoseconds % SecondNs);

        std::array<pollfd, 2> Handles{};
        Handles[0] = {m_State->Handle, POLLIN, 0};
        Handles[1] = {m_State->WakeHandle, POLLIN, 0};
        if (ppoll(Handles.data(), Handles.size(), &Timeout, nullptr) <= 0)
        {
            return false;
        }
        if (Handles[1].revents != 0)
        {
            eventfd_t Ignored = 0;
            eventfd_read(m_State->WakeHandle, &Ignored);
        }
        return Handles[0].revents != 0;
    }

    void UdpSocket::Wake()
    {
        if (m_State != nullptr)
        {
            eventfd_write(m_State->WakeHandle, 1);
        }
    }

    NetEndpoint UdpSocket::LocalEndpoint() const
    {
        sockaddr_storage Address{};
        socklen_t Length = sizeof(Address);
        if (m_State == nullptr || getsockname(m_State->Handle, reinterpret_cast<sockaddr*>(&Address), &Length) != 0)
        {
            return {};
        }
        return FromSockaddr(Address);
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
