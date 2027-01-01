#include "HostResolver.h"
#include "Platform.h"
#include "TcpListener.h"
#include "TcpSocket.h"
#include "TransportTestUtils.h"
#include "UdpTransport.h"

#include <algorithm>
#include <array>
#include <catch2/catch_all.hpp>
#include <chrono>
#include <thread>

using namespace Fling;
using namespace std::chrono_literals;

namespace
{
    /** Localhost is quick. The limit is large for a busy CI machine. */
    constexpr std::chrono::nanoseconds Patience = 20s;

    /** Waits until t_Count datagrams are there, or the time is over. */
    std::vector<std::pair<NetEndpoint, String>> WaitForTexts(NetTransport& t_Transport, const std::size_t t_Count)
    {
        std::vector<std::pair<NetEndpoint, String>> Texts;
        const auto End = std::chrono::steady_clock::now() + Patience;
        while (Texts.size() < t_Count && std::chrono::steady_clock::now() < End)
        {
            t_Transport.Wait(100ms);
            for (auto& Text : NetTest::ReceiveTexts(t_Transport))
            {
                Texts.push_back(std::move(Text));
            }
        }
        return Texts;
    }

    std::unique_ptr<UdpTransport> OpenUdp(const IpAddress& t_Address, const uint16 t_Port = 0)
    {
        String Error;
        std::unique_ptr<UdpTransport> Transport = UdpTransport::Open({.Local = {t_Address, t_Port}}, Error);
        INFO(Error);
        REQUIRE(Transport != nullptr);
        REQUIRE(Transport->LocalEndpoint().Port != 0);
        return Transport;
    }

    TcpListener OpenListener(const IpAddress& t_Address)
    {
        String Error;
        std::optional<TcpListener> Listener = TcpListener::Open({.Local = {t_Address, 0}}, Error);
        INFO(Error);
        REQUIRE(Listener.has_value());
        REQUIRE(Listener->LocalEndpoint().Port != 0);
        return std::move(*Listener);
    }

    TcpSocket StartConnect(const NetEndpoint& t_Remote)
    {
        String Error;
        std::optional<TcpSocket> Socket = TcpSocket::Connect(t_Remote, Error);
        INFO(Error);
        REQUIRE(Socket.has_value());
        return std::move(*Socket);
    }

    SocketResult WaitForConnect(TcpSocket& t_Socket, String& t_OutError)
    {
        const auto End = std::chrono::steady_clock::now() + Patience;
        SocketResult Result = t_Socket.FinishConnect(t_OutError);
        while (Result == SocketResult::WouldBlock && std::chrono::steady_clock::now() < End)
        {
            t_Socket.Wait(100ms);
            Result = t_Socket.FinishConnect(t_OutError);
        }
        return Result;
    }

    TcpSocket WaitForAccept(TcpListener& t_Listener)
    {
        const auto End = std::chrono::steady_clock::now() + Patience;
        SocketResult Result = SocketResult::Failed;
        std::optional<TcpSocket> Socket = t_Listener.Accept(Result);
        while (!Socket.has_value() && std::chrono::steady_clock::now() < End)
        {
            CHECK(Result == SocketResult::WouldBlock);
            t_Listener.Wait(100ms);
            Socket = t_Listener.Accept(Result);
        }
        REQUIRE(Socket.has_value());
        CHECK(Result == SocketResult::Ok);
        return std::move(*Socket);
    }

    /** Receives until the connection ends, there are t_Count bytes, or the time is over. */
    std::vector<uint8> ReceiveBytes(TcpSocket& t_Socket, const std::size_t t_Count, SocketResult& t_OutResult)
    {
        std::vector<uint8> Bytes;
        const auto End = std::chrono::steady_clock::now() + Patience;
        while (Bytes.size() < t_Count && std::chrono::steady_clock::now() < End)
        {
            std::array<uint8, 4096> Buffer{};
            const std::size_t Got = t_Socket.Receive(Buffer, t_OutResult);
            Bytes.insert(Bytes.end(), Buffer.begin(), Buffer.begin() + static_cast<std::ptrdiff_t>(Got));
            if (t_OutResult == SocketResult::WouldBlock)
            {
                t_Socket.Wait(100ms);
            }
            else if (t_OutResult != SocketResult::Ok)
            {
                break;
            }
        }
        return Bytes;
    }
} // namespace

// The one test on real sockets. Everything else uses the loopback and the simulated transport.
TEST_CASE("Sockets on localhost", "[NetCore][UdpSocket][TcpSocket]")
{
    const std::unique_ptr<UdpTransport> Server = OpenUdp(IpAddress::Any());
    const NetEndpoint ServerV4{IpAddress::Loopback(), Server->LocalEndpoint().Port};
    SocketResult Result = SocketResult::Failed;

    SECTION("a round trip over IPv4, on the socket that serves both families")
    {
        const std::unique_ptr<UdpTransport> Client = OpenUdp(IpAddress::Loopback());
        REQUIRE(NetTest::SendText(*Client, ServerV4, "ping"));
        const auto AtServer = WaitForTexts(*Server, 1);
        REQUIRE(AtServer.size() == 1);
        CHECK(AtServer[0].second == "ping");
        CHECK(AtServer[0].first == Client->LocalEndpoint());

        REQUIRE(NetTest::SendText(*Server, AtServer[0].first, "pong"));
        const auto AtClient = WaitForTexts(*Client, 1);
        REQUIRE(AtClient.size() == 1);
        CHECK(AtClient[0].second == "pong");
        CHECK(AtClient[0].first == ServerV4);
    }

    SECTION("a round trip over IPv6, when the machine has it")
    {
        String Error;
        const std::unique_ptr<UdpTransport> Client =
            UdpTransport::Open({.Local = {*IpAddress::Parse("::1"), 0}}, Error);
        if (Client != nullptr)
        {
            REQUIRE(NetTest::SendText(*Client, {*IpAddress::Parse("::1"), ServerV4.Port}, "ping"));
            const auto AtServer = WaitForTexts(*Server, 1);
            REQUIRE(AtServer.size() == 1);
            CHECK(AtServer[0].first == Client->LocalEndpoint());
            REQUIRE(NetTest::SendText(*Server, AtServer[0].first, "pong"));
            CHECK(WaitForTexts(*Client, 1).size() == 1);
        }
    }

    SECTION("many datagrams in one call, more than one system call takes")
    {
        const std::unique_ptr<UdpTransport> Client = OpenUdp(IpAddress::Loopback());
        constexpr std::size_t Count = 150;
        std::array<std::array<uint8, 2>, Count> Bytes{};
        std::vector<Datagram> Items;
        for (std::size_t Index = 0; Index < Count; ++Index)
        {
            Bytes[Index] = {static_cast<uint8>(Index), 7};
            Items.push_back({ServerV4, Bytes[Index]});
        }
        REQUIRE(Client->Send(Items, Result) == Count);
        REQUIRE(Result == SocketResult::Ok);

        // Localhost keeps the order
        std::vector<uint8> Numbers;
        const auto End = std::chrono::steady_clock::now() + Patience;
        while (Numbers.size() < Count && std::chrono::steady_clock::now() < End)
        {
            Server->Wait(100ms);
            std::array<std::array<uint8, 16>, Count> Buffers{};
            std::vector<Datagram> Received;
            for (auto& Buffer : Buffers)
            {
                Received.push_back({{}, Buffer});
            }
            const uint32 Got = Server->Receive(Received, Result);
            CHECK(Result == (Got > 0 ? SocketResult::Ok : SocketResult::WouldBlock));
            for (uint32 Index = 0; Index < Got; ++Index)
            {
                REQUIRE(Received[Index].Bytes.size() == 2);
                Numbers.push_back(Received[Index].Bytes[0]);
            }
        }
        REQUIRE(Numbers.size() == Count);
        CHECK(std::is_sorted(Numbers.begin(), Numbers.end()));
    }

    SECTION("a datagram that does not fit in the buffer is empty, and the next one is whole")
    {
        const std::unique_ptr<UdpTransport> Client = OpenUdp(IpAddress::Loopback());
        REQUIRE(NetTest::SendText(*Client, ServerV4, "much too long"));
        REQUIRE(NetTest::SendText(*Client, ServerV4, "fits"));

        std::vector<String> Texts;
        const auto End = std::chrono::steady_clock::now() + Patience;
        while (Texts.size() < 2 && std::chrono::steady_clock::now() < End)
        {
            Server->Wait(100ms);
            std::array<uint8, 4> Buffer{};
            Datagram Item{{}, Buffer};
            if (Server->Receive({&Item, 1}, Result) == 1)
            {
                CHECK(Item.Remote == Client->LocalEndpoint());
                Texts.emplace_back(Item.Bytes.begin(), Item.Bytes.end());
            }
        }
        CHECK(Texts == std::vector<String>{"", "fits"});
    }

    SECTION("an empty datagram arrives, also when it has no buffer")
    {
        const Datagram Nothing{ServerV4, {}};
        CHECK(Server->Send({&Nothing, 1}, Result) == 1);
        CHECK(Result == SocketResult::Ok);
        const auto Texts = WaitForTexts(*Server, 1);
        REQUIRE(Texts.size() == 1);
        CHECK(Texts[0].second.empty());
    }

    SECTION("send stops at the datagram that cannot go, and says why")
    {
        std::vector<uint8> Small(8);
        std::vector<uint8> Huge(MaxDatagramBytes + 1000);
        const std::array<Datagram, 3> TooBig = {{{ServerV4, Small}, {ServerV4, Huge}, {ServerV4, Small}}};
        CHECK(Server->Send(TooBig, Result) == 1);
        CHECK(Result == SocketResult::TooBig);

#if FLING_LINUX
        // The IPv6 loopback takes 65488 bytes in one piece (its MTU is 65536). Without "don't fragment" the OS would
        // split this one and send it
        String V6Error;
        if (UdpSocket::Open({.Local = {*IpAddress::Parse("::1"), 0}}, V6Error).has_value())
        {
            std::vector<uint8> TwoPieces(65500);
            const Datagram Item{{*IpAddress::Parse("::1"), ServerV4.Port}, TwoPieces};
            CHECK(Server->Send({&Item, 1}, Result) == 0);
            CHECK(Result == SocketResult::TooBig);
        }
#endif

        const std::array<Datagram, 2> NoPort = {{{ServerV4, Small}, {{IpAddress::Loopback(), 0}, Small}}};
        CHECK(Server->Send(NoPort, Result) == 1);
        CHECK(Result == SocketResult::Unreachable);

        // An IPv4 socket has no way to an IPv6 address
        const std::unique_ptr<UdpTransport> V4Only = OpenUdp(IpAddress::Loopback());
        const Datagram ToV6{{*IpAddress::Parse("2001:db8::1"), 9}, Small};
        CHECK(V4Only->Send({&ToV6, 1}, Result) == 0);
        CHECK(Result == SocketResult::Unreachable);
    }

    SECTION("a client that closed does not break the socket of the server")
    {
        // On Windows, the next receive would fail. The socket turns SIO_UDP_CONNRESET off, and Receive skips the error
        std::unique_ptr<UdpTransport> Gone = OpenUdp(IpAddress::Loopback());
        const NetEndpoint GoneEndpoint = Gone->LocalEndpoint();
        Gone.reset();
        for (int32 Count = 0; Count < 5; ++Count)
        {
            NetTest::SendText(*Server, GoneEndpoint, "anybody there?");
        }
        std::this_thread::sleep_for(50ms);

        std::array<uint8, 16> Buffer{};
        Datagram Item{{}, Buffer};
        CHECK(Server->Receive({&Item, 1}, Result) == 0);
        CHECK(Result == SocketResult::WouldBlock);

        const std::unique_ptr<UdpTransport> Client = OpenUdp(IpAddress::Loopback());
        REQUIRE(NetTest::SendText(*Client, ServerV4, "hello"));
        CHECK(WaitForTexts(*Server, 1).size() == 1);
    }

    SECTION("a port that is in use is an error with a text")
    {
        const std::unique_ptr<UdpTransport> First = OpenUdp(IpAddress::Loopback());
        String Error;
        CHECK(UdpTransport::Open({.Local = First->LocalEndpoint()}, Error) == nullptr);
        CHECK_FALSE(Error.empty());
    }

    SECTION("Wait ends at the time, at a datagram, and at Wake")
    {
        CHECK_FALSE(Server->Wait(0ns));
        CHECK_FALSE(Server->Wait(1ms));
        CHECK_FALSE(Server->Wait(-1ns));

        // Wake before Wait counts for the next Wait, and only for that one
        const auto Start = std::chrono::steady_clock::now();
        Server->Wake();
        CHECK_FALSE(Server->Wait(Patience));
        CHECK(std::chrono::steady_clock::now() - Start < Patience);
        // Windows can end a wait up to one timer period (15.6 ms) early, so this only shows that it sleeps at all
        const auto SecondStart = std::chrono::steady_clock::now();
        CHECK_FALSE(Server->Wait(60ms));
        CHECK(std::chrono::steady_clock::now() - SecondStart >= 5ms);

        const auto ThreadStart = std::chrono::steady_clock::now();
        std::thread Waker(
            [&Server]()
            {
                std::this_thread::sleep_for(20ms);
                Server->Wake();
            });
        Server->Wait(Patience);
        Waker.join();
        CHECK(std::chrono::steady_clock::now() - ThreadStart < Patience);

        // It stays true until the datagram is received
        const std::unique_ptr<UdpTransport> Client = OpenUdp(IpAddress::Loopback());
        REQUIRE(NetTest::SendText(*Client, ServerV4, "a"));
        REQUIRE(NetTest::SendText(*Client, ServerV4, "b"));
        CHECK(Server->Wait(Patience));
        CHECK(Server->Wait(Patience));
        std::array<uint8, 16> Buffer{};
        Datagram Item{{}, Buffer};
        CHECK(Server->Receive({&Item, 1}, Result) == 1);
        CHECK(Server->Wait(Patience));
        CHECK(WaitForTexts(*Server, 1).size() == 1);
        CHECK_FALSE(Server->Wait(1ms));
    }

    SECTION("a socket that was moved from is closed")
    {
        String Error;
        std::optional<UdpSocket> First = UdpSocket::Open({.Local = {IpAddress::Loopback(), 0}}, Error);
        REQUIRE(First.has_value());
        const NetEndpoint Endpoint = First->LocalEndpoint();
        UdpSocket Second = std::move(*First);
        CHECK(Second.LocalEndpoint() == Endpoint);

        CHECK(First->Send({}, Result) == 0);
        CHECK(Result == SocketResult::Closed);
        CHECK(First->Receive({}, Result) == 0);
        CHECK(Result == SocketResult::Closed);
        CHECK_FALSE(First->Wait(Patience));
        First->Wake();
        CHECK(First->LocalEndpoint() == NetEndpoint{});
    }

    SECTION("the OS resolves localhost")
    {
        HostResolver Resolver;
        const uint32 Request = Resolver.Resolve("localhost", 7777);
        HostResult Answer;
        const auto End = std::chrono::steady_clock::now() + Patience;
        while (!Resolver.Poll(Answer) && std::chrono::steady_clock::now() < End)
        {
            std::this_thread::sleep_for(1ms);
        }
        INFO(Answer.Error);
        CHECK(Answer.Request == Request);
        REQUIRE_FALSE(Answer.Endpoints.empty());
        for (const NetEndpoint& Endpoint : Answer.Endpoints)
        {
            CHECK(Endpoint.Address.IsLoopback());
            CHECK(Endpoint.Port == 7777);
        }
    }

    SECTION("TCP: a round trip, and each side finishes")
    {
        TcpListener Listener = OpenListener(IpAddress::Loopback());
        TcpSocket Client = StartConnect(Listener.LocalEndpoint());
        TcpSocket Accepted = WaitForAccept(Listener);
        String Error;
        REQUIRE(WaitForConnect(Client, Error) == SocketResult::Ok);
        CHECK(Error.empty());
        CHECK(Accepted.FinishConnect(Error) == SocketResult::Ok);
        CHECK(Client.RemoteEndpoint() == Listener.LocalEndpoint());
        CHECK(Accepted.RemoteEndpoint() == Client.LocalEndpoint());
        CHECK(Accepted.LocalEndpoint() == Listener.LocalEndpoint());

        std::array<uint8, 8> Buffer{};
        CHECK(Accepted.Receive(Buffer, Result) == 0);
        CHECK(Result == SocketResult::WouldBlock);

        const std::vector<uint8> Ping = {1, 2, 3, 4};
        CHECK(Client.Send(Ping, Result) == 4);
        CHECK(Result == SocketResult::Ok);
        CHECK(Client.Send({}, Result) == 0);
        CHECK(Result == SocketResult::Ok);
        Client.FinishSending();

        // An empty buffer does not look like the end of the connection
        CHECK(Accepted.Wait(Patience));
        CHECK(Accepted.Receive({}, Result) == 0);
        CHECK(Result == SocketResult::Ok);
        CHECK(ReceiveBytes(Accepted, 100, Result) == Ping);
        CHECK(Result == SocketResult::Closed);

        // Only one direction is finished. The listener is not needed for the connection
        {
            const TcpListener Gone = std::move(Listener);
        }
        const std::vector<uint8> Pong = {9, 8};
        CHECK(Accepted.Send(Pong, Result) == 2);
        CHECK(ReceiveBytes(Client, 2, Result) == Pong);
        {
            const TcpSocket Gone = std::move(Accepted);
        }
        CHECK(ReceiveBytes(Client, 1, Result).empty());
        CHECK(Result == SocketResult::Closed);
    }

    SECTION("TCP: a send that is larger than the buffers goes in pieces")
    {
        TcpListener Listener = OpenListener(IpAddress::Loopback());
        TcpSocket Client = StartConnect(Listener.LocalEndpoint());
        TcpSocket Accepted = WaitForAccept(Listener);
        String Error;
        REQUIRE(WaitForConnect(Client, Error) == SocketResult::Ok);

        std::vector<uint8> Large(32 * 1024 * 1024);
        for (std::size_t Index = 0; Index < Large.size(); ++Index)
        {
            Large[Index] = static_cast<uint8>((Index * 31) ^ (Index >> 12));
        }

        std::vector<uint8> Arrived;
        Arrived.reserve(Large.size());
        std::vector<uint8> Buffer(256 * 1024);
        std::size_t Sent = 0;
        bool WasFull = false;
        const auto End = std::chrono::steady_clock::now() + Patience;
        while (Arrived.size() < Large.size() && std::chrono::steady_clock::now() < End)
        {
            if (Sent < Large.size())
            {
                Sent += Client.Send(std::span<const uint8>(Large).subspan(Sent), Result);
                REQUIRE(Result == (Sent == Large.size() ? SocketResult::Ok : SocketResult::WouldBlock));
                WasFull = WasFull || Result == SocketResult::WouldBlock;
            }
            Accepted.Wait(100ms);
            std::size_t Got = 0;
            do
            {
                Got = Accepted.Receive(Buffer, Result);
                Arrived.insert(Arrived.end(), Buffer.begin(), Buffer.begin() + static_cast<std::ptrdiff_t>(Got));
            } while (Got > 0);
            REQUIRE(Result == SocketResult::WouldBlock);
            if (Sent < Large.size())
            {
                // Everything was received, so there is room again
                CHECK(Client.Wait(Patience, TcpWait::Send));
            }
        }
#if FLING_LINUX
        // Windows can take a large send whole
        CHECK(WasFull);
#endif
        // Not CHECK(Arrived == Large), which would print all of it
        const bool Same = Arrived == Large;
        CHECK(Same);
    }

    SECTION("TCP: a listener on every address serves both families")
    {
        TcpListener Listener = OpenListener(IpAddress::Any());
        const uint16 Port = Listener.LocalEndpoint().Port;
        String Error;
        TcpSocket V4 = StartConnect({IpAddress::Loopback(), Port});
        const TcpSocket AcceptedV4 = WaitForAccept(Listener);
        REQUIRE(WaitForConnect(V4, Error) == SocketResult::Ok);
        CHECK(AcceptedV4.RemoteEndpoint() == V4.LocalEndpoint());

        if (UdpSocket::Open({.Local = {*IpAddress::Parse("::1"), 0}}, Error).has_value())
        {
            TcpSocket V6 = StartConnect({*IpAddress::Parse("::1"), Port});
            const TcpSocket AcceptedV6 = WaitForAccept(Listener);
            REQUIRE(WaitForConnect(V6, Error) == SocketResult::Ok);
            CHECK(AcceptedV6.RemoteEndpoint() == V6.LocalEndpoint());
        }
    }

    SECTION("TCP: no listener, a port in use, and an address that is not one")
    {
        String Error;
        NetEndpoint Free;
        {
            const TcpListener Listener = OpenListener(IpAddress::Loopback());
            Free = Listener.LocalEndpoint();
            CHECK_FALSE(TcpListener::Open({.Local = Free}, Error).has_value());
            CHECK_FALSE(Error.empty());
        }

        Error.clear();
        std::optional<TcpSocket> Refused = TcpSocket::Connect(Free, Error);
        if (Refused.has_value())
        {
            CHECK(WaitForConnect(*Refused, Error) == SocketResult::Unreachable);
            CHECK(Refused->Send(std::array<uint8, 1>{}, Result) == 0);
            CHECK(Result == SocketResult::Unreachable);
            std::array<uint8, 1> Buffer{};
            CHECK(Refused->Receive(Buffer, Result) == 0);
            CHECK(Result == SocketResult::Unreachable);
            CHECK(Refused->Wait(Patience));
        }
        CHECK_FALSE(Error.empty());

        CHECK_FALSE(TcpSocket::Connect({IpAddress::Loopback(), 0}, Error).has_value());
        CHECK_FALSE(TcpSocket::Connect({IpAddress::Any(), 80}, Error).has_value());
    }

    SECTION("TCP: a connection that broke is not a clean end")
    {
        TcpListener Listener = OpenListener(IpAddress::Loopback());
        TcpSocket Client = StartConnect(Listener.LocalEndpoint());
        String Error;
        const std::vector<uint8> Bytes(16);
        {
            TcpSocket Accepted = WaitForAccept(Listener);
            REQUIRE(WaitForConnect(Client, Error) == SocketResult::Ok);
            REQUIRE(Client.Send(Bytes, Result) == Bytes.size());
            // Closed with bytes that nobody received, so the OS resets the connection
            REQUIRE(Accepted.Wait(Patience));
        }
        // Whichever call sees it first, and however often it is asked. On Linux, Send would end the process with
        // SIGPIPE without MSG_NOSIGNAL
        if (GENERATE(false, true))
        {
            CHECK(Client.Wait(Patience));
            CHECK(Client.Send(Bytes, Result) == 0);
            CHECK(Result == SocketResult::Failed);
        }
        for (int32 Count = 0; Count < 3; ++Count)
        {
            CHECK(ReceiveBytes(Client, 1, Result).empty());
            CHECK(Result == SocketResult::Failed);
            CHECK(Client.Send(Bytes, Result) == 0);
            CHECK(Result == SocketResult::Failed);
            CHECK(Client.Wait(Patience, TcpWait::Send));
        }
    }

    SECTION("TCP: Wait sees that the connection was made")
    {
        const TcpListener Listener = OpenListener(IpAddress::Loopback());
        TcpSocket Client = StartConnect(Listener.LocalEndpoint());
        // No FinishConnect before it, so Wait is the first to see it. Nothing comes to receive
        CHECK(Client.Wait(Patience));
        String Error;
        CHECK(Client.FinishConnect(Error) == SocketResult::Ok);
        CHECK_FALSE(Client.Wait(1ms));
    }

    SECTION("TCP: FinishSending before anything asked if it is connected")
    {
        TcpListener Listener = OpenListener(IpAddress::Loopback());
        TcpSocket Client = StartConnect(Listener.LocalEndpoint());
        TcpSocket Accepted = WaitForAccept(Listener);
        Client.FinishSending();
        // FinishSending can be the first to see that it is connected. Wait still tells it
        CHECK(Client.Wait(Patience));
        String Error;
        CHECK(WaitForConnect(Client, Error) == SocketResult::Ok);
        CHECK(ReceiveBytes(Accepted, 1, Result).empty());
        CHECK(Result == SocketResult::Closed);
    }

    SECTION("TCP: a wait for room does not end because of bytes or the end of the other side")
    {
        TcpListener Listener = OpenListener(IpAddress::Loopback());
        TcpSocket Client = StartConnect(Listener.LocalEndpoint());
        TcpSocket Accepted = WaitForAccept(Listener);
        String Error;
        REQUIRE(WaitForConnect(Client, Error) == SocketResult::Ok);
        const bool Unread = GENERATE(false, true);
        CAPTURE(Unread);
        if (Unread)
        {
            REQUIRE(Client.Send(std::array<uint8, 1>{}, Result) == 1);
        }
        else
        {
            Client.FinishSending();
        }
        REQUIRE(Accepted.Wait(Patience));

        // Fill the buffers. Localhost can still move some bytes from one buffer to the other, so also wait a little.
        // A limit, because Windows may take any amount
        const std::vector<uint8> Piece(1024 * 1024);
        constexpr std::size_t Limit = 64 * 1024 * 1024;
        std::size_t Sent = 0;
        bool IsFull = false;
        while (!IsFull && Sent < Limit)
        {
            Sent += Accepted.Send(Piece, Result);
            IsFull = Result == SocketResult::WouldBlock && !Accepted.Wait(100ms, TcpWait::Send);
        }
#if FLING_LINUX
        REQUIRE(IsFull);
#endif
        if (IsFull)
        {
            // It may return early now and then, but it must sleep
            int32 Returns = 0;
            const auto End = std::chrono::steady_clock::now() + 200ms;
            while (std::chrono::steady_clock::now() < End)
            {
                CHECK_FALSE(Accepted.Wait(50ms, TcpWait::Send));
                ++Returns;
            }
            CHECK(Returns < 20);
            CHECK(Accepted.Wait(Patience, TcpWait::Receive));

            CHECK(ReceiveBytes(Client, Sent, Result).size() == Sent);
            CHECK(Accepted.Wait(Patience, TcpWait::Send));
        }
    }

    SECTION("TCP: Wait ends at the time and at Wake")
    {
        TcpListener Listener = OpenListener(IpAddress::Loopback());
        CHECK_FALSE(Listener.Wait(1ms));
        const auto Start = std::chrono::steady_clock::now();
        Listener.Wake();
        CHECK_FALSE(Listener.Wait(Patience));

        TcpSocket Client = StartConnect(Listener.LocalEndpoint());
        const TcpSocket Accepted = WaitForAccept(Listener);
        String Error;
        REQUIRE(WaitForConnect(Client, Error) == SocketResult::Ok);
        CHECK_FALSE(Client.Wait(1ms));
        CHECK(Client.Wait(Patience, TcpWait::Send));
        CHECK(Client.Wait(Patience, TcpWait::ReceiveOrSend));
        Client.Wake();
        CHECK_FALSE(Client.Wait(Patience));
        CHECK(std::chrono::steady_clock::now() - Start < Patience);
    }

    SECTION("TCP: one wait for a listener and many connections")
    {
        // More than the 64 events that one wait of Windows can take
        constexpr std::size_t Count = 70;
        TcpListener Listener = OpenListener(IpAddress::Loopback());
        std::vector<TcpSocket> Clients;
        std::vector<TcpSocket> Accepted;
        String Error;
        for (std::size_t i = 0; i < Count; ++i)
        {
            Clients.push_back(StartConnect(Listener.LocalEndpoint()));
            CHECK(Listener.WaitForAny(Patience, {}));
            Accepted.push_back(WaitForAccept(Listener));
            REQUIRE(WaitForConnect(Clients.back(), Error) == SocketResult::Ok);
        }
        std::vector<TcpWaitItem> Items;
        for (TcpSocket& Each : Accepted)
        {
            Items.push_back({.Socket = &Each});
        }
        const auto WhoIsReady = [&]
        {
            std::vector<std::size_t> Ready;
            for (std::size_t i = 0; i < Items.size(); ++i)
            {
                if (Items[i].IsReady)
                {
                    Ready.push_back(i);
                }
            }
            return Ready;
        };
        // A wait can return early, so wait until something is ready
        const auto WaitUntilReady = [&]
        {
            const auto GiveUp = std::chrono::steady_clock::now() + Patience;
            do
            {
                CHECK_FALSE(Listener.WaitForAny(Patience, Items));
            } while (WhoIsReady().empty() && std::chrono::steady_clock::now() < GiveUp);
            return WhoIsReady();
        };

        std::array<uint8, 1> OneByte{};
        // The first and the last one, and again while the bytes are not received
        const std::array<uint8, 2> Bytes{1, 2};
        for (const std::size_t Index : {std::size_t{0}, Count - 1})
        {
            REQUIRE(Clients[Index].Send(Bytes, Result) == Bytes.size());
            CHECK(WaitUntilReady() == std::vector<std::size_t>{Index});
            CHECK(Accepted[Index].Receive(OneByte, Result) == 1);
            CHECK(WaitUntilReady() == std::vector<std::size_t>{Index});
            CHECK(Accepted[Index].Receive(OneByte, Result) == 1);
        }
        CHECK_FALSE(Listener.WaitForAny(1ms, Items));
        CHECK(WhoIsReady().empty());

        // Each socket has its own reason to wait
        Items[3].For = TcpWait::Send;
        CHECK(WaitUntilReady() == std::vector<std::size_t>{3});
        Items[3].For = TcpWait::Receive;

        // A wake from another thread, before the time is over
        const auto Start = std::chrono::steady_clock::now();
        std::thread Waker(
            [&]
            {
                std::this_thread::sleep_for(20ms);
                Listener.Wake();
            });
        CHECK_FALSE(Listener.WaitForAny(Patience, Items));
        Waker.join();
        CHECK(WhoIsReady().empty());
        CHECK(std::chrono::steady_clock::now() - Start < Patience);

        // A new connection, and none when the caller does not want to know
        const TcpSocket Late = StartConnect(Listener.LocalEndpoint());
        CHECK(Listener.Wait(Patience));
        CHECK_FALSE(Listener.WaitForAny(1ms, Items, false));
        CHECK(Listener.WaitForAny(Patience, Items));
        CHECK(WhoIsReady().empty());

        // The end of a connection. After this wait, the socket can wait alone again
        Clients.pop_back();
        REQUIRE(Listener.WaitForAny(Patience, Items));
        CHECK(Accepted.back().Wait(Patience));
        CHECK(ReceiveBytes(Accepted.back(), 1, Result).empty());
        CHECK(Result == SocketResult::Closed);
        REQUIRE(Clients[1].Send(Bytes, Result) == Bytes.size());
        CHECK(Accepted[1].Wait(Patience));
        CHECK_FALSE(Accepted[2].Wait(1ms));
    }

    SECTION("TCP: a socket and a listener that were moved from are closed")
    {
        TcpListener First = OpenListener(IpAddress::Loopback());
        const TcpListener Second = std::move(First);
        CHECK_FALSE(First.Accept(Result).has_value());
        CHECK(Result == SocketResult::Closed);
        CHECK_FALSE(First.Wait(Patience));
        First.Wake();
        CHECK(First.LocalEndpoint() == NetEndpoint{});

        TcpSocket Client = StartConnect(Second.LocalEndpoint());
        const TcpSocket Moved = std::move(Client);
        std::array<uint8, 1> Buffer{};
        String Error;
        CHECK(Client.FinishConnect(Error) == SocketResult::Closed);
        CHECK(Client.Send(Buffer, Result) == 0);
        CHECK(Result == SocketResult::Closed);
        CHECK(Client.Receive(Buffer, Result) == 0);
        CHECK(Result == SocketResult::Closed);
        CHECK_FALSE(Client.Wait(Patience));
        Client.FinishSending();
        Client.Wake();
        CHECK(Client.LocalEndpoint() == NetEndpoint{});
        CHECK(Client.RemoteEndpoint() == NetEndpoint{});
    }
}

TEST_CASE("A datagram knows the address of this machine that it came to", "[NetCore][UdpSocket]")
{
    // All of 127.0.0.0/8 is this machine
    const IpAddress Second = IpAddress::FromV4(127, 0, 0, 2);
    const auto Everywhere = OpenUdp(IpAddress::Any());
    const auto Client = OpenUdp(IpAddress::Loopback());
    std::vector<uint8> Bytes(10);
    std::vector<uint8> Buffer(100);
    SocketResult Result{};
    const Datagram Question{{Second, Everywhere->LocalEndpoint().Port}, Bytes};
    REQUIRE(Client->Send({&Question, 1}, Result) == 1);
    REQUIRE(Everywhere->Wait(Patience));
    Datagram Arrived{{}, Buffer};
    REQUIRE(Everywhere->Receive({&Arrived, 1}, Result) == 1);
    CHECK(Arrived.Local == Second);

#if FLING_WINDOWS
    // Windows receives on all of 127.0.0.0/8, but sends only from an address that an adapter has. That it refuses this
    // one shows that it gets the address. Wine ignores the address, so this fails there
    const Datagram Refused{Client->LocalEndpoint(), Bytes, Second};
    CHECK(Everywhere->Send({&Refused, 1}, Result) == 0);
    CHECK(Result == SocketResult::Unreachable);
    const IpAddress From = IpAddress::FromV4(127, 0, 0, 1);
#else
    // An address that the OS would not pick
    const IpAddress From = Second;
#endif
    // The other way
    const Datagram Answer{Client->LocalEndpoint(), Bytes, From};
    REQUIRE(Everywhere->Send({&Answer, 1}, Result) == 1);
    REQUIRE(Client->Wait(Patience));
    Datagram Back{{}, Buffer};
    REQUIRE(Client->Receive({&Back, 1}, Result) == 1);
    CHECK(Back.Remote == NetEndpoint{From, Everywhere->LocalEndpoint().Port});
}
