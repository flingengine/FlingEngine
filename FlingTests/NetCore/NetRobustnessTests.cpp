#include "BulkStream.h"
#include "LoopbackTransport.h"
#include "MessageStream.h"
#include "NetDriverTestUtils.h"
#include "NetPacket.h"
#include "NetSendBudget.h"
#include "Platform.h"
#include "SimulatedTransport.h"
#include "UdpTransport.h"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstring>
#include <deque>
#include <limits>
#include <thread>
#include <vector>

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

    /** All that a server sends goes through one pipe, as the upload of a player who is also the server. */
    class PipeTransport final : public NetTransport
    {
    public:
        PipeTransport(std::unique_ptr<NetTransport> t_Inner, const int64 t_BytesPerSecond, const int64 t_BufferNs)
            : m_Inner(std::move(t_Inner)), m_BytesPerSecond(t_BytesPerSecond), m_BufferNs(t_BufferNs)
        {
        }

        uint32 Send(const std::span<const Datagram> t_Datagrams, SocketResult& t_Result) override
        {
            t_Result = SocketResult::Ok;
            const int64 Now = PlatformTime::NowNanoseconds();
            for (const Datagram& Item : t_Datagrams)
            {
                const int64 Start = Math::Max(Now, m_FreeNs);
                if (Start - Now > m_BufferNs)
                {
                    continue;
                }
                const auto Size = static_cast<int64>(Item.Bytes.size() + NetSendBudget::HeaderBytes);
                m_FreeNs = Start + Size * 1000 * NsPerMs / m_BytesPerSecond;
                m_Held.push_back({m_FreeNs, Item.Remote, {Item.Bytes.begin(), Item.Bytes.end()}});
            }
            Flush();
            return static_cast<uint32>(t_Datagrams.size());
        }

        uint32 Receive(const std::span<Datagram> t_Datagrams, SocketResult& t_Result) override
        {
            Flush();
            return m_Inner->Receive(t_Datagrams, t_Result);
        }

        bool Wait(const std::chrono::nanoseconds t_Timeout) override { return m_Inner->Wait(t_Timeout); }
        void Wake() override { m_Inner->Wake(); }
        NetEndpoint LocalEndpoint() const override { return m_Inner->LocalEndpoint(); }

    private:
        struct Held
        {
            int64 DueNs = 0;
            NetEndpoint Remote;
            std::vector<uint8> Bytes;
        };

        void Flush()
        {
            while (!m_Held.empty() && m_Held.front().DueNs <= PlatformTime::NowNanoseconds())
            {
                const Datagram Item{m_Held.front().Remote, m_Held.front().Bytes};
                SocketResult Result = SocketResult::Ok;
                m_Inner->Send({&Item, 1}, Result);
                m_Held.pop_front();
            }
        }

        std::unique_ptr<NetTransport> m_Inner;
        std::deque<Held> m_Held;
        int64 m_BytesPerSecond = 0;
        int64 m_BufferNs = 0;
        int64 m_FreeNs = 0;
    };

    /** A machine whose own address changes. Notes the address that each packet leaves from. */
    class MovingTransport final : public NetTransport
    {
    public:
        struct State
        {
            IpAddress Local;
            IpAddress LastSentFrom;
        };

        MovingTransport(std::unique_ptr<NetTransport> t_Inner, std::shared_ptr<State> t_State)
            : m_Inner(std::move(t_Inner)), m_State(std::move(t_State))
        {
        }

        uint32 Send(const std::span<const Datagram> t_Datagrams, SocketResult& t_Result) override
        {
            m_State->LastSentFrom = t_Datagrams.back().Local;
            return m_Inner->Send(t_Datagrams, t_Result);
        }

        uint32 Receive(const std::span<Datagram> t_Datagrams, SocketResult& t_Result) override
        {
            const uint32 Count = m_Inner->Receive(t_Datagrams, t_Result);
            for (Datagram& Item : t_Datagrams.first(Count))
            {
                Item.Local = m_State->Local;
            }
            return Count;
        }

        bool Wait(const std::chrono::nanoseconds t_Timeout) override { return m_Inner->Wait(t_Timeout); }
        void Wake() override { m_Inner->Wake(); }
        NetEndpoint LocalEndpoint() const override { return m_Inner->LocalEndpoint(); }

    private:
        std::unique_ptr<NetTransport> m_Inner;
        std::shared_ptr<State> m_State;
    };
} // namespace

TEST_CASE("A hitch of the game does not drop unreliable messages", "[NetCore][NetRobustness]")
{
    NetWorld World;
    const NetDriverDesc Desc = WithStreams({MessageStream::Describe("Messages", {NetChannelMode::Unreliable})});
    Node& Server = World.AddServer(Desc);
    Node& Client = World.Add(Desc);
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(1000);
    REQUIRE(Connection->IsOpen());
    uint32 Arrived = 0;
    Client.OnStep = [&]()
    {
        NetMessage Message;
        while (static_cast<MessageStream&>(Connection->Stream(0)).Poll(Message))
        {
            ++Arrived;
        }
    };
    // It sends a message, and then works for 300 ms before NetDriver::Send
    Server.IsGameRunning = false;
    for (uint32 Count = 0; Count < 20; ++Count)
    {
        REQUIRE(static_cast<MessageStream&>(FirstOf(Server)->Stream(0)).Send(0, std::vector<uint8>(20)));
        World.Run(300);
        Server.Driver->Send();
    }
    World.Run(100);
    CHECK(Arrived == 20);
}

TEST_CASE("Connections that share one upload do not fill its queue", "[NetCore][NetRobustness]")
{
    PlatformTime::ScopedVirtualClock Clock{1000 * NsPerMs};
    const auto Network = std::make_shared<LoopbackNetwork>();
    const NetEndpoint Address{IpAddress::Loopback(), 7777};
    NetDriverDesc Desc = WithStreams({BulkStream::Describe("Bulk", BulkDirection::ToClient)});
    String Error;
    std::vector<std::unique_ptr<NetDriver>> Clients;
    std::vector<std::shared_ptr<NetConnection>> Connections;
    for (uint32 Count = 0; Count < 4; ++Count)
    {
        Clients.push_back(NetDriver::Create(LoopbackTransport::Open(Network, {}), Desc, Error));
        Connections.push_back(Clients.back()->Connect(Address));
    }
    Desc.AcceptsConnections = true;
    // Its buffer holds a second, as in many home routers
    const auto Server = NetDriver::Create(
        std::make_unique<PipeTransport>(LoopbackTransport::Open(Network, Address), 64 * 1024, 1000 * NsPerMs),
        Desc,
        Error);
    REQUIRE(Server != nullptr);

    double PingSum = 0;
    uint64 PingCount = 0;
    std::vector<std::size_t> Arrived(Clients.size());
    for (int64 Ms = 0; Ms < 60'000; ++Ms)
    {
        Clock.Clock().Advance(NsPerMs);
        Server->Pump();
        for (const auto& Client : Clients)
        {
            Client->Pump();
        }
        if (Ms % 33 != 0)
        {
            continue;
        }
        Server->Receive();
        for (const auto& Item : Server->Connections())
        {
            auto& Bulk = static_cast<BulkStream&>(Item->Stream(0));
            while (Bulk.WaitingCount() < 4)
            {
                REQUIRE(Bulk.Send(std::vector<uint8>(20'000)));
            }
            if (Ms > 20'000)
            {
                PingSum += Item->Stats().PingMs;
                ++PingCount;
            }
        }
        Server->Send();
        Server->Pump();
        for (std::size_t Index = 0; Index < Clients.size(); ++Index)
        {
            Clients[Index]->Receive();
            std::vector<uint8> Payload;
            while (static_cast<BulkStream&>(Connections[Index]->Stream(0)).Poll(Payload))
            {
                Arrived[Index] += Payload.size();
            }
            Clients[Index]->Send();
            Clients[Index]->Pump();
        }
    }
    REQUIRE(PingCount > 0);
    INFO("mean ping " << PingSum / static_cast<double>(PingCount));
    CHECK(PingSum / static_cast<double>(PingCount) < 150);
    for (const std::size_t Bytes : Arrived)
    {
        // A fair share of a pipe that is used well would be 960 KiB
        CHECK(Bytes > 400 * 1024);
    }
}

TEST_CASE("A server answers from its new address", "[NetCore][NetRobustness]")
{
    PlatformTime::ScopedVirtualClock Clock{1000 * NsPerMs};
    const auto Network = std::make_shared<LoopbackNetwork>();
    const NetEndpoint Address{IpAddress::Loopback(), 7777};
    const auto State = std::make_shared<MovingTransport::State>();
    State->Local = IpAddress::FromV4(10, 0, 0, 1);
    NetDriverDesc Desc = WithStreams({MessageStream::Describe("Messages", {NetChannelMode::Unreliable})});
    String Error;
    const auto Client = NetDriver::Create(LoopbackTransport::Open(Network, {}), Desc, Error);
    Desc.AcceptsConnections = true;
    const auto Server = NetDriver::Create(
        std::make_unique<MovingTransport>(LoopbackTransport::Open(Network, Address), State), Desc, Error);
    const auto Connection = Client->Connect(Address);
    const auto Run = [&](const int64 t_Ms)
    {
        for (int64 Ms = 0; Ms < t_Ms; ++Ms)
        {
            Clock.Clock().Advance(NsPerMs);
            for (NetDriver* Driver : {Server.get(), Client.get()})
            {
                Driver->Receive();
                Driver->Send();
                Driver->Pump();
            }
        }
    };
    Run(1000);
    REQUIRE(Connection->IsOpen());
    CHECK(State->LastSentFrom == State->Local);
    State->Local = IpAddress::FromV4(10, 0, 0, 2);
    Run(1000);
    CHECK(Connection->IsOpen());
    CHECK(State->LastSentFrom == State->Local);
}

TEST_CASE("Unreliable messages are not old after a break or behind a busy channel", "[NetCore][NetRobustness]")
{
    NetWorld World;
    NetDriverDesc Desc = WithStreams(
        {MessageStream::Describe("Messages", {NetChannelMode::ReliableOrdered, NetChannelMode::Unreliable})});
    Desc.Settings.MaxBytesPerSecond = Desc.Settings.StartBytesPerSecond;
    Node& Server = World.AddServer(Desc);
    Node& Client = World.Add(Desc);
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(1000);
    REQUIRE(Connection->IsOpen());
    bool IsCut = false;
    const auto Cable = [&IsCut](std::vector<uint8>&)
    {
        return !IsCut;
    };
    Server.Cable->OnSend = Cable;
    Client.Cable->OnSend = Cable;
    Server.OnStep = [&]()
    {
        REQUIRE(static_cast<MessageStream&>(FirstOf(Server)->Stream(0)).Send(1, StampedMessage(20, World.NowMs())));
    };
    int64 OldestMs = 0;
    uint32 Arrived = 0;
    Client.OnStep = [&]()
    {
        NetMessage Message;
        while (static_cast<MessageStream&>(Connection->Stream(0)).Poll(Message))
        {
            if (Message.Channel == 1)
            {
                OldestMs = Math::Max(OldestMs, World.NowMs() - StampOf(Message));
                ++Arrived;
            }
        }
    };
    SECTION("A break")
    {
        World.Run(1000);
        IsCut = true;
        World.Run(6000);
        IsCut = false;
        World.Run(3000);
    }
    SECTION("A busy channel")
    {
        for (uint32 Count = 0; Count < 12; ++Count)
        {
            REQUIRE(static_cast<MessageStream&>(FirstOf(Server)->Stream(0)).Send(0, std::vector<uint8>(16'384)));
        }
        World.Run(15'000);
    }
    CHECK(Connection->IsOpen());
    CHECK(Arrived > 50);
    CHECK(OldestMs < 400);
}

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
    SECTION("The Accepted is lost")
    {
        Client.Cable->OnReceive = [&LostCount](const std::span<const uint8> t_Bytes)
        {
            const bool IsLost =
                LostCount == 0 && !t_Bytes.empty() && t_Bytes[0] == static_cast<uint8>(NetPacketType::Accepted);
            LostCount += IsLost ? 1 : 0;
            return !IsLost;
        };
    }
    SECTION("A short break, and then the first goodbye is lost too")
    {
        Client.Cable->OnReceive =
            [&LostCount, &World, EndMs = int64{0}, HasLostGoodbye = false](const std::span<const uint8> t_Bytes) mutable
        {
            if (LostCount == 0 && t_Bytes[0] == static_cast<uint8>(NetPacketType::Accepted))
            {
                LostCount = 1;
                EndMs = World.NowMs() + 130;
            }
            if (World.NowMs() < EndMs)
            {
                return false;
            }
            const bool IsLost = !HasLostGoodbye && t_Bytes[0] == static_cast<uint8>(NetPacketType::Disconnect);
            HasLostGoodbye = HasLostGoodbye || IsLost;
            return !IsLost;
        };
    }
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
    std::vector<IpAddress> Addresses = {IpAddress::FromV4(127, 0, 0, 1)};
#if !FLING_WINDOWS
    // Windows sends only from an address that an adapter has, and this is none
    Addresses.push_back(IpAddress::FromV4(127, 0, 0, 2));
#endif
    for (const IpAddress& Address : Addresses)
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
