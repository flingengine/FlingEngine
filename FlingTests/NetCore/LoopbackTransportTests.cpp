#include "LoopbackTransport.h"
#include "TransportTestUtils.h"

#include <array>
#include <catch2/catch_all.hpp>
#include <chrono>
#include <thread>

using namespace Fling;
using namespace std::chrono_literals;

TEST_CASE("Loopback transports send to each other through memory", "[NetCore][Loopback]")
{
    const auto Network = std::make_shared<LoopbackNetwork>(3);
    const auto Server = LoopbackTransport::Open(Network, {IpAddress::Any(), 7777});
    const auto Client = LoopbackTransport::Open(Network);
    REQUIRE(Server != nullptr);
    REQUIRE(Client != nullptr);
    const NetEndpoint ServerEndpoint{IpAddress::Loopback(), 7777};
    CHECK(Server->LocalEndpoint() == ServerEndpoint);
    SocketResult Result = SocketResult::Failed;

    SECTION("in order, with the sender")
    {
        CHECK(NetTest::SendText(*Client, ServerEndpoint, "a"));
        CHECK(NetTest::SendText(*Client, ServerEndpoint, "b"));
        const std::vector<std::pair<NetEndpoint, String>> Expected = {{Client->LocalEndpoint(), "a"},
                                                                      {Client->LocalEndpoint(), "b"}};
        CHECK(NetTest::ReceiveTexts(*Server) == Expected);
        CHECK(NetTest::ReceiveTexts(*Server).empty());
        CHECK(NetTest::ReceiveTexts(*Client).empty());
    }

    SECTION("a full queue loses the newest, and nobody there is not an error")
    {
        for (const StringView Text : {"a", "b", "c", "d"})
        {
            CHECK(NetTest::SendText(*Client, ServerEndpoint, Text));
        }
        CHECK(NetTest::ReceiveTexts(*Server).size() == 3);
        CHECK(NetTest::SendText(*Client, {IpAddress::Loopback(), 1}, "a"));
    }

    SECTION("a datagram that does not fit is empty, and one that is too big is refused")
    {
        CHECK(NetTest::SendText(*Client, ServerEndpoint, "long text"));
        std::array<uint8, 4> Buffer{};
        Datagram Item{{}, Buffer};
        CHECK(Server->Receive({&Item, 1}, Result) == 1);
        CHECK(Item.Bytes.empty());

        std::vector<uint8> Huge(MaxDatagramBytes + 1);
        const Datagram HugeItem{ServerEndpoint, Huge};
        CHECK(Client->Send({&HugeItem, 1}, Result) == 0);
        CHECK(Result == SocketResult::TooBig);
    }

    SECTION("an endpoint has one owner, and is free after it")
    {
        CHECK(LoopbackTransport::Open(Network, ServerEndpoint) == nullptr);
        const auto V4Any = LoopbackTransport::Open(Network, {IpAddress::FromV4(0, 0, 0, 0), 9999});
        REQUIRE(V4Any != nullptr);
        CHECK(V4Any->LocalEndpoint().Address == IpAddress::Loopback());
        auto Other = LoopbackTransport::Open(Network, {IpAddress::Loopback(), 8888});
        REQUIRE(Other != nullptr);
        Other.reset();
        CHECK(LoopbackTransport::Open(Network, {IpAddress::Loopback(), 8888}) != nullptr);
    }

    SECTION("ports are given in order, and a taken one is skipped")
    {
        const uint16 First = Client->LocalEndpoint().Port;
        const auto Taken = LoopbackTransport::Open(Network, {IpAddress::Loopback(), static_cast<uint16>(First + 1)});
        const auto Next = LoopbackTransport::Open(Network);
        CHECK(Next->LocalEndpoint().Port == First + 2);
    }

    SECTION("Wait ends at a datagram from another thread, at Wake, and at the time")
    {
        CHECK_FALSE(Server->Wait(1ms));
        Server->Wake();
        CHECK_FALSE(Server->Wait(20s));
        std::thread Sender([&]() { NetTest::SendText(*Client, ServerEndpoint, "a"); });
        CHECK(Server->Wait(20s));
        Sender.join();
        CHECK(Server->Wait(0ns));
        CHECK(NetTest::ReceiveTexts(*Server).size() == 1);
    }
}
