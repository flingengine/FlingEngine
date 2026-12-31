#include "HostResolver.h"
#include "Platform.h"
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
} // namespace

// The one test on real sockets. Everything else uses the loopback and the simulated transport.
TEST_CASE("UDP sockets on localhost", "[NetCore][UdpSocket]")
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
}
