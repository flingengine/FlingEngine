#include "Platform.h"
#include "Socket.h"

#include <algorithm>
#include <system_error>
#include <thread>
#include <utility>

#if FLING_WINDOWS
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace Fling
{
    namespace
    {
#if FLING_WINDOWS
        using NativeSocket = SOCKET;
        using PollEntry = WSAPOLLFD;
        using ByteCount = int;
        constexpr int SendFlags = 0;

        /** Windows needs a start call before the first socket. */
        bool StartSockets()
        {
            static const bool s_Started = []()
            {
                WSADATA Data;
                return WSAStartup(MAKEWORD(2, 2), &Data) == 0;
            }();
            return s_Started;
        }

        int LastError()
        {
            return WSAGetLastError();
        }

        bool WouldBlockError(const int t_Error)
        {
            return t_Error == WSAEWOULDBLOCK;
        }

        void CloseNative(const NativeSocket t_Socket)
        {
            closesocket(t_Socket);
        }
#else
        using NativeSocket = int;
        using PollEntry = pollfd;
        using ByteCount = size_t;
        // A write to a connection that closed is an error here, not a signal that ends the process
#ifdef MSG_NOSIGNAL
        constexpr int SendFlags = MSG_NOSIGNAL;
#else
        constexpr int SendFlags = 0;
#endif

        bool StartSockets()
        {
            return true;
        }

        int LastError()
        {
            return errno;
        }

        bool WouldBlockError(const int t_Error)
        {
            return t_Error == EAGAIN || t_Error == EWOULDBLOCK || t_Error == EINTR;
        }

        void CloseNative(const NativeSocket t_Socket)
        {
            close(t_Socket);
        }
#endif

        String ErrorText(const char* t_What)
        {
            return String(t_What) + ": " + std::system_category().message(LastError());
        }

        sockaddr_in LocalAddress(const uint16 t_Port)
        {
            sockaddr_in Address{};
            Address.sin_family = AF_INET;
            Address.sin_port = htons(t_Port);
            Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            return Address;
        }

        void SetOption(const NativeSocket t_Socket, const int t_Level, const int t_Option)
        {
            const int On = 1;
            setsockopt(t_Socket, t_Level, t_Option, reinterpret_cast<const char*>(&On), sizeof(On));
        }
    } // namespace

    Socket::Socket(Socket&& t_Other) noexcept : m_Handle(std::exchange(t_Other.m_Handle, Invalid))
    {
    }

    Socket& Socket::operator=(Socket&& t_Other) noexcept
    {
        if (this != &t_Other)
        {
            Close();
            m_Handle = std::exchange(t_Other.m_Handle, Invalid);
        }
        return *this;
    }

    void Socket::Close()
    {
        if (IsOpen())
        {
            CloseNative(static_cast<NativeSocket>(std::exchange(m_Handle, Invalid)));
        }
    }

    Socket Socket::Make(String& t_OutError)
    {
        if (!StartSockets())
        {
            t_OutError = "cannot start Windows Sockets";
            return Socket();
        }
        const NativeSocket Native = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
#if FLING_WINDOWS
        if (Native == INVALID_SOCKET)
#else
        if (Native < 0)
#endif
        {
            t_OutError = ErrorText("cannot make a socket");
            return Socket();
        }
        return Socket(static_cast<Handle>(Native));
    }

    bool Socket::StopBlocking() const
    {
        const NativeSocket Native = static_cast<NativeSocket>(m_Handle);
        // A request and its answer are small: send each at once
        SetOption(Native, IPPROTO_TCP, TCP_NODELAY);
#if FLING_WINDOWS
        u_long On = 1;
        return ioctlsocket(Native, FIONBIO, &On) == 0;
#else
#ifdef SO_NOSIGPIPE
        SetOption(Native, SOL_SOCKET, SO_NOSIGPIPE);
#endif
        // A process that the game starts does not get the socket
        return fcntl(Native, F_SETFL, fcntl(Native, F_GETFL) | O_NONBLOCK) == 0 &&
               fcntl(Native, F_SETFD, FD_CLOEXEC) == 0;
#endif
    }

    Socket Socket::Listen(const uint16 t_Port, uint16& t_OutPort, String& t_OutError)
    {
        Socket Result = Make(t_OutError);
        if (!Result.IsOpen())
        {
            return Result;
        }
        const NativeSocket Native = static_cast<NativeSocket>(Result.m_Handle);
#if FLING_WINDOWS
        // Without it another program can take the same port, and get our clients
        SetOption(Native, SOL_SOCKET, SO_EXCLUSIVEADDRUSE);
#else
        // A port that a run before used a moment ago is free
        SetOption(Native, SOL_SOCKET, SO_REUSEADDR);
#endif
        sockaddr_in Address = LocalAddress(t_Port);
        socklen_t Size = sizeof(Address);
        if (bind(Native, reinterpret_cast<const sockaddr*>(&Address), sizeof(Address)) != 0 || listen(Native, 8) != 0 ||
            getsockname(Native, reinterpret_cast<sockaddr*>(&Address), &Size) != 0 || !Result.StopBlocking())
        {
            t_OutError = ErrorText(("cannot listen on 127.0.0.1:" + std::to_string(t_Port)).c_str());
            return Socket();
        }
        t_OutPort = ntohs(Address.sin_port);
        return Result;
    }

    Socket Socket::Connect(const uint16 t_Port, String& t_OutError)
    {
        Socket Result = Make(t_OutError);
        if (!Result.IsOpen())
        {
            return Result;
        }
        // This computer accepts or refuses at once, so this connect may block
        const sockaddr_in Address = LocalAddress(t_Port);
        if (connect(static_cast<NativeSocket>(Result.m_Handle),
                    reinterpret_cast<const sockaddr*>(&Address),
                    sizeof(Address)) != 0 ||
            !Result.StopBlocking())
        {
            t_OutError = ErrorText(("cannot connect to 127.0.0.1:" + std::to_string(t_Port)).c_str());
            return Socket();
        }
        return Result;
    }

    Socket Socket::Accept() const
    {
        const NativeSocket Native = accept(static_cast<NativeSocket>(m_Handle), nullptr, nullptr);
#if FLING_WINDOWS
        if (Native == INVALID_SOCKET)
#else
        if (Native < 0)
#endif
        {
            return Socket();
        }
        Socket Result(static_cast<Handle>(Native));
        return Result.StopBlocking() ? std::move(Result) : Socket();
    }

    Socket::IoResult Socket::Read(char* t_Out, const size_t t_Size, size_t& t_OutRead) const
    {
        const auto Got = recv(static_cast<NativeSocket>(m_Handle), t_Out, static_cast<ByteCount>(t_Size), 0);
        t_OutRead = Got > 0 ? static_cast<size_t>(Got) : 0;
        if (Got > 0)
        {
            return IoResult::Done;
        }
        return Got < 0 && WouldBlockError(LastError()) ? IoResult::WouldBlock : IoResult::Closed;
    }

    Socket::IoResult Socket::Write(const char* t_Data, const size_t t_Size, size_t& t_OutWritten) const
    {
        const auto Sent = send(static_cast<NativeSocket>(m_Handle), t_Data, static_cast<ByteCount>(t_Size), SendFlags);
        t_OutWritten = Sent > 0 ? static_cast<size_t>(Sent) : 0;
        if (Sent >= 0)
        {
            return IoResult::Done;
        }
        return WouldBlockError(LastError()) ? IoResult::WouldBlock : IoResult::Closed;
    }

    void Socket::Wait(std::vector<WaitItem>& t_Items, const std::chrono::milliseconds t_Timeout)
    {
        std::vector<PollEntry> Entries;
        for (const WaitItem& Item : t_Items)
        {
            PollEntry Entry{};
            Entry.fd = static_cast<NativeSocket>(Item.Target->m_Handle);
            Entry.events = static_cast<short>((Item.ToRead ? POLLIN : 0) | (Item.ToWrite ? POLLOUT : 0));
            Entries.push_back(Entry);
        }
        const int Timeout = static_cast<int>(t_Timeout.count());
#if FLING_WINDOWS
        const int Ready = WSAPoll(Entries.data(), static_cast<ULONG>(Entries.size()), Timeout);
#else
        const int Ready = poll(Entries.data(), static_cast<nfds_t>(Entries.size()), Timeout);
#endif
        if (Ready < 0)
        {
            // A signal, or the system is out of memory. Do not turn the loop of the caller into a busy one
            std::this_thread::sleep_for(std::min(t_Timeout, std::chrono::milliseconds(10)));
        }
        for (size_t i = 0; i < t_Items.size(); ++i)
        {
            const int Events = Ready > 0 ? Entries[i].revents : 0;
            // After an error or a close a read says what happened
            t_Items[i].CanRead = (Events & (POLLIN | POLLERR | POLLHUP | POLLNVAL)) != 0;
            t_Items[i].CanWrite = (Events & POLLOUT) != 0;
            t_Items[i].HasFailed = (Events & (POLLERR | POLLHUP | POLLNVAL)) != 0;
        }
    }
} // namespace Fling
