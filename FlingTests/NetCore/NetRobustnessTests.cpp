#include "BulkStream.h"
#include "LoopbackTransport.h"
#include "MessageStream.h"
#include "NetDriverTestUtils.h"
#include "NetPacket.h"
#include "NetSendBudget.h"
#include "SimulatedTransport.h"
#include "UdpTransport.h"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstring>
#include <limits>
#include <thread>

// What an adversarial review of the module found: each test failed before the fix.

using namespace Fling;
using namespace Fling::NetTest;

namespace
{
    std::shared_ptr<NetConnection> FirstOf(const Node& t_Node)
    {
        const auto All = t_Node.Driver->Connections();
        return All.empty() ? nullptr : All.front();
    }

    NetDriverDesc WithStreams(std::vector<NetStreamDesc> t_Streams)
    {
        NetDriverDesc Desc;
        Desc.Streams = std::move(t_Streams);
        return Desc;
    }

    std::vector<uint8> StampedMessage(const std::size_t t_Size, const int64 t_NowMs)
    {
        std::vector<uint8> Bytes(t_Size);
        std::memcpy(Bytes.data(), &t_NowMs, sizeof(t_NowMs));
        return Bytes;
    }

    int64 StampOf(const NetMessage& t_Message)
    {
        int64 Stamp = 0;
        std::memcpy(&Stamp, t_Message.Bytes.data(), sizeof(Stamp));
        return Stamp;
    }

    /** The average budget of a server that always has something to send. */
    uint64 AverageBudget(const NetSimSettings& t_Sim, const int64 t_Ms)
    {
        NetWorld World;
        NetDriverDesc Desc = WithStreams({BulkStream::Describe("Bulk", BulkDirection::ToClient)});
        Node& Client = World.Add(Desc);
        Desc.AcceptsConnections = true;
        Node& Server = World.Add(Desc, World.ServerEndpoint(), &t_Sim);
        const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
        World.Run(1000);
        REQUIRE(Connection->IsOpen());
        uint64 Sum = 0;
        uint64 Count = 0;
        Server.OnStep = [&]()
        {
            const auto Item = FirstOf(Server);
            auto& Bulk = static_cast<BulkStream&>(Item->Stream(0));
            while (Bulk.WaitingCount() < 2)
            {
                REQUIRE(Bulk.Send(std::vector<uint8>(1024 * 1024)));
            }
            Sum += Item->Stats().BudgetBytesPerSecond;
            ++Count;
        };
        Client.OnStep = [&]()
        {
            std::vector<uint8> Payload;
            while (static_cast<BulkStream&>(Connection->Stream(0)).Poll(Payload))
            {
            }
        };
        World.Run(t_Ms);
        return Sum / Count;
    }
} // namespace

TEST_CASE("Random loss and jitter do not use up the send budget", "[NetCore][NetRobustness]")
{
    // The largest budget is 256 KiB per second
    NetSimSettings Sim;
    Sim.LagMs = 50;
    SECTION("2% loss")
    {
        Sim.LossPercent = 2;
        CHECK(AverageBudget(Sim, 60'000) > 180 * 1024);
    }
    SECTION("5% loss")
    {
        Sim.LossPercent = 5;
        CHECK(AverageBudget(Sim, 60'000) > 128 * 1024);
    }
    SECTION("Jitter")
    {
        Sim.LagMs = 20;
        Sim.JitterMs = 100;
        CHECK(AverageBudget(Sim, 60'000) > 128 * 1024);
    }
}

TEST_CASE("The send budget can be as large as its type", "[NetCore][NetRobustness]")
{
    NetSettings Settings;
    Settings.StartBytesPerSecond = std::numeric_limits<uint32>::max();
    Settings.MaxBytesPerSecond = std::numeric_limits<uint32>::max();
    REQUIRE(Settings.Check().empty());
    NetSendBudget Budget(Settings, 0);
    NetSendWindow::Result Acks;
    Acks.DeliveredCount = 20;
    Budget.OnSent(std::numeric_limits<uint32>::max());
    Budget.OnAcks(Acks, NetPing(), 400 * NsPerMs);
    CHECK(Budget.BytesPerSecond() == std::numeric_limits<uint32>::max());
}

TEST_CASE("Unreliable messages are not old when they arrive", "[NetCore][NetRobustness]")
{
    // Much more than the budget
    std::size_t Size = 200;
    uint32 PerStep = 4;
    uint32 Rate = 32'768;
    SECTION("Small messages")
    {
    }
    SECTION("Small messages and a small budget")
    {
        Rate = 8192;
    }
    SECTION("The longest messages")
    {
        Size = MessageStream::MaxMessageBytes;
        PerStep = 1;
    }
    NetWorld World;
    NetDriverDesc Desc = WithStreams({MessageStream::Describe("Messages", {NetChannelMode::Unreliable})});
    Desc.Settings.MinBytesPerSecond = Rate;
    Desc.Settings.StartBytesPerSecond = Rate;
    Desc.Settings.MaxBytesPerSecond = Rate;
    Node& Server = World.AddServer(Desc);
    Node& Client = World.Add(Desc);
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(500);
    REQUIRE(Connection->IsOpen());
    Server.OnStep = [&]()
    {
        for (uint32 Count = 0; Count < PerStep; ++Count)
        {
            CHECK(static_cast<MessageStream&>(FirstOf(Server)->Stream(0)).Send(0, StampedMessage(Size, World.NowMs())));
        }
    };
    int64 WorstMs = 0;
    uint64 ArrivedBytes = 0;
    Client.OnStep = [&]()
    {
        NetMessage Message;
        while (static_cast<MessageStream&>(Connection->Stream(0)).Poll(Message))
        {
            WorstMs = Math::Max(WorstMs, World.NowMs() - StampOf(Message));
            ArrivedBytes += Message.Bytes.size();
        }
    };
    World.Run(20'000);
    CHECK(WorstMs < 1000);
    // The budget was used for messages that arrived
    CHECK(ArrivedBytes > uint64{Rate} * 20 / 2);
}

TEST_CASE("What was sent before Disconnect still goes out", "[NetCore][NetRobustness]")
{
    NetWorld World;
    const NetDriverDesc Desc = WithStreams({MessageStream::Describe("Messages", {NetChannelMode::ReliableOrdered})});
    Node& Server = World.AddServer(Desc);
    Node& Client = World.Add(Desc);
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(500);
    const auto OnServer = FirstOf(Server);
    REQUIRE(OnServer != nullptr);
    REQUIRE(static_cast<MessageStream&>(OnServer->Stream(0)).Send(0, std::vector<uint8>(10)));
    Server.Driver->Send();
    OnServer->Disconnect(NetDisconnectReason::Kicked, "The match is over");
    World.Run(500);
    CHECK(Connection->DisconnectReason() == NetDisconnectReason::Kicked);
    NetMessage Message;
    CHECK(static_cast<MessageStream&>(Connection->Stream(0)).Poll(Message));
}

TEST_CASE("A player who is kicked at once knows why", "[NetCore][NetRobustness]")
{
    NetWorld World;
    Node& Server = World.AddServer({});
    Node& Client = World.Add({});
    uint32 LostCount = 0;
    Client.Cable->OnReceive = [&LostCount](const std::span<const uint8> t_Bytes)
    {
        const bool IsLost =
            LostCount == 0 && !t_Bytes.empty() && t_Bytes[0] == static_cast<uint8>(NetPacketType::Accepted);
        LostCount += IsLost ? 1 : 0;
        return !IsLost;
    };
    uint32 ConnectionCount = 0;
    Server.OnStep = [&]()
    {
        if (const auto Item = FirstOf(Server))
        {
            ++ConnectionCount;
            Item->Disconnect(NetDisconnectReason::Kicked, "You are banned");
        }
    };
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(10'000);
    CHECK(LostCount == 1);
    CHECK(Connection->DisconnectReason() == NetDisconnectReason::Kicked);
    CHECK(Connection->DisconnectText() == "You are banned");
    CHECK(ConnectionCount == 1);
}

TEST_CASE("Only a server kicks", "[NetCore][NetRobustness]")
{
    NetWorld World;
    Node& Server = World.AddServer({});
    Node& Client = World.Add({});
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(500);
    REQUIRE(Connection->IsOpen());
    Connection->Disconnect(NetDisconnectReason::Kicked, "By the client");
    World.Run(500);
    CHECK(Server.LastReason() == NetDisconnectReason::RemoteRequest);
}

TEST_CASE("A connection that has ended takes no messages", "[NetCore][NetRobustness]")
{
    NetWorld World;
    const NetDriverDesc Desc = WithStreams({MessageStream::Describe("Messages", {NetChannelMode::ReliableOrdered}),
                                            BulkStream::Describe("Bulk", BulkDirection::Both)});
    World.AddServer(Desc);
    Node& Client = World.Add(Desc);
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(500);
    REQUIRE(Connection->IsOpen());
    Connection->Disconnect();
    World.Run(500);
    REQUIRE(Connection->Status() == NetConnectionStatus::Disconnected);
    CHECK_FALSE(static_cast<MessageStream&>(Connection->Stream(0)).Send(0, std::vector<uint8>(4)));
    CHECK_FALSE(static_cast<BulkStream&>(Connection->Stream(1)).Send(std::vector<uint8>(4)));
}

TEST_CASE("A slow heartbeat does not delay a message", "[NetCore][NetRobustness]")
{
    NetWorld World;
    NetDriverDesc Desc = WithStreams({MessageStream::Describe("Messages", {NetChannelMode::ReliableOrdered})});
    Desc.Settings.HeartbeatMs = 2000;
    Desc.Settings.UnstableMs = 5000;
    Desc.Settings.TimeoutMs = 20'000;
    REQUIRE(Desc.Settings.Check().empty());
    Node& Server = World.AddServer(Desc);
    Node& Client = World.Add(Desc);
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(500);
    REQUIRE(Connection->IsOpen());
    int64 NextMs = World.NowMs() + 3100;
    Server.OnStep = [&]()
    {
        if (World.NowMs() >= NextMs)
        {
            NextMs = World.NowMs() + 3100;
            CHECK(static_cast<MessageStream&>(FirstOf(Server)->Stream(0)).Send(0, StampedMessage(8, World.NowMs())));
        }
    };
    int64 WorstMs = 0;
    uint32 Count = 0;
    Client.OnStep = [&]()
    {
        NetMessage Message;
        while (static_cast<MessageStream&>(Connection->Stream(0)).Poll(Message))
        {
            WorstMs = Math::Max(WorstMs, World.NowMs() - StampOf(Message));
            ++Count;
        }
    };
    World.Run(60'000);
    CHECK(Count > 15);
    CHECK(WorstMs < 100);
}

TEST_CASE("A driver does not connect to itself", "[NetCore][NetRobustness]")
{
    NetWorld World;
    Node& Server = World.AddServer({});
    const auto Connection = Server.Driver->Connect(World.ServerEndpoint());
    World.Run(500);
    CHECK(Connection->Status() == NetConnectionStatus::Disconnected);
    CHECK(Connection->DisconnectReason() == NetDisconnectReason::NoAnswer);
    CHECK(Server.Driver->Connections().empty());
}

TEST_CASE("The simulated network has no lag when it is set to none", "[NetCore][NetRobustness]")
{
    const PlatformTime::ScopedVirtualClock Clock{1000 * NsPerMs};
    const auto Network = std::make_shared<LoopbackNetwork>();
    const auto Receiver = LoopbackTransport::Open(Network, {});
    NetSimSettings Settings;
    Settings.LagMs = 10'000;
    SimulatedTransport Sender(LoopbackTransport::Open(Network, {}), Settings);
    std::vector<uint8> Bytes(10);
    std::vector<uint8> Buffer(100);
    SocketResult Result{};
    const Datagram Item{Receiver->LocalEndpoint(), Bytes};
    CHECK(Sender.Send({&Item, 1}, Result) == 1);
    Sender.SetSettings({});
    CHECK(Sender.Send({&Item, 1}, Result) == 1);
    // This sends what is due
    Sender.Receive({}, Result);
    Datagram Arrived{{}, Buffer};
    CHECK(Receiver->Receive({&Arrived, 1}, Result) == 1);
}

TEST_CASE("The goodbye goes through the simulated network", "[NetCore][NetRobustness]")
{
    NetWorld World;
    Node& Server = World.AddServer({});
    NetSimSettings Sim;
    Sim.LagMs = 100;
    Node& Client = World.Add({}, {}, &Sim);
    Client.Driver->Connect(World.ServerEndpoint());
    World.Run(1000);
    REQUIRE(Server.Driver->Connections().size() == 1);
    Client.Driver.reset();
    World.Run(1000);
    CHECK(Server.Driver->Connections().empty());
    CHECK(Server.LastReason() == NetDisconnectReason::RemoteRequest);
}

TEST_CASE("A server answers from the address that the client asked", "[NetCore][NetRobustness]")
{
    // The server listens on all addresses. All of 127.0.0.0/8 is this machine, so this is a machine with two addresses
    for (const IpAddress& Address : {IpAddress::FromV4(127, 0, 0, 1), IpAddress::FromV4(127, 0, 0, 2)})
    {
        CAPTURE(Address.ToString());
        String Error;
        NetDriverDesc Desc;
        Desc.AcceptsConnections = true;
        const auto Server = NetDriver::Create(UdpTransport::Open({}, Error), Desc, Error);
        REQUIRE(Server != nullptr);
        const auto Client = NetDriver::Create(UdpTransport::Open({}, Error), {}, Error);
        REQUIRE(Client != nullptr);
        REQUIRE(Server->Start());
        REQUIRE(Client->Start());
        const auto Connection = Client->Connect({Address, Server->LocalEndpoint().Port});
        for (uint32 Count = 0; Count < 500 && !Connection->IsOpen(); ++Count)
        {
            Server->Receive();
            Client->Receive();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(Connection->IsOpen());
    }
}
