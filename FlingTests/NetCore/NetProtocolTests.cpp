#include "BulkStream.h"
#include "MathUtils.h"
#include "NetDriverTestUtils.h"
#include "NetPacket.h"
#include "SimRandom.h"
#include "UdpTransport.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <catch2/catch_all.hpp>
#include <chrono>
#include <deque>
#include <thread>
#include <utility>

using namespace Fling;
using namespace Fling::NetTest;

namespace
{
    using Status = NetConnectionStatus;
    using Reason = NetDisconnectReason;

    bool IsType(const std::span<const uint8> t_Bytes, const NetPacketType t_Type)
    {
        return !t_Bytes.empty() && t_Bytes[0] == static_cast<uint8>(t_Type);
    }

    /** Reliable and unreliable channels, and one more ordered one, so that they must not hold each other up. */
    constexpr uint32 ChannelCount = 4;
    constexpr uint32 UnreliableChannel = 2;

    NetDriverDesc SoakDesc(const std::shared_ptr<Record>& t_Record)
    {
        NetDriverDesc Desc;
        Desc.Streams.push_back(RecorderStream::Describe(t_Record, NetStreamBudget::Always));
        Desc.Streams.push_back(MessageStream::Describe("Messages",
                                                       {NetChannelMode::ReliableOrdered,
                                                        NetChannelMode::ReliableUnordered,
                                                        NetChannelMode::Unreliable,
                                                        NetChannelMode::ReliableOrdered}));
        Desc.Streams.push_back(BulkStream::Describe("Bulk", BulkDirection::Both));
        return Desc;
    }

    /** The size and every byte come from the seed, the channel and the number, so the receiver can check them all. */
    std::vector<uint8> MakeBytes(const uint64 t_Seed, const uint32 t_Number, const uint32 t_Largest)
    {
        SimRandom Random(t_Seed, t_Number);
        const bool IsLarge = Random.RangeInclusive(0, 19) == 0;
        const int32 Largest = static_cast<int32>(IsLarge ? t_Largest : Math::Min<uint32>(t_Largest, 300));
        std::vector<uint8> Bytes(static_cast<std::size_t>(Random.RangeInclusive(4, Largest)));
        for (std::size_t Index = 0; Index < Bytes.size(); ++Index)
        {
            Bytes[Index] = static_cast<uint8>(Index < 4 ? t_Number >> (8 * Index) : Random.NextU64());
        }
        return Bytes;
    }

    /** One way of a connection: what was sent, and what came out. */
    struct Flow
    {
        uint64 Seed = 0;
        std::array<uint32, ChannelCount> Sent{};
        std::array<std::vector<uint32>, ChannelCount> Arrived;
        uint32 PayloadsSent = 0;
        uint32 PayloadsArrived = 0;
        uint32 Wrong = 0;

        uint64 SeedOf(const uint32 t_Channel) const { return Seed * 16 + t_Channel; }

        void Send(NetConnection& t_Connection, SimRandom& t_Random)
        {
            auto& Messages = static_cast<MessageStream&>(t_Connection.Stream(1));
            for (uint32 Channel = 0; Channel < ChannelCount; ++Channel)
            {
                const int32 Count = t_Random.RangeInclusive(-2, 2);
                for (int32 Index = 0; Index < Count; ++Index)
                {
                    const auto Bytes = MakeBytes(SeedOf(Channel), Sent[Channel], MessageStream::MaxMessageBytes);
                    Sent[Channel] += Messages.Send(Channel, Bytes) ? 1 : 0;
                }
            }
            auto& Bulk = static_cast<BulkStream&>(t_Connection.Stream(2));
            if (Bulk.WaitingCount() < 2 && t_Random.RangeInclusive(0, 20) == 0)
            {
                Wrong += Bulk.Send(MakeBytes(SeedOf(ChannelCount), PayloadsSent, 100'000)) ? 0 : 1;
                ++PayloadsSent;
            }
        }

        void Receive(NetConnection& t_Connection)
        {
            NetMessage Message;
            while (static_cast<MessageStream&>(t_Connection.Stream(1)).Poll(Message))
            {
                uint32 Number = 0;
                for (uint32 Index = 0; Index < 4; ++Index)
                {
                    Number |= static_cast<uint32>(Message.Bytes.at(Index)) << (8 * Index);
                }
                const auto Expected = MakeBytes(SeedOf(Message.Channel), Number, MessageStream::MaxMessageBytes);
                Wrong += Message.Bytes == Expected ? 0 : 1;
                Arrived[Message.Channel].push_back(Number);
            }
            std::vector<uint8> Payload;
            while (static_cast<BulkStream&>(t_Connection.Stream(2)).Poll(Payload))
            {
                Wrong += Payload == MakeBytes(SeedOf(ChannelCount), PayloadsArrived, 100'000) ? 0 : 1;
                ++PayloadsArrived;
            }
        }

        void Check() const
        {
            CHECK(Wrong == 0);
            CHECK(PayloadsArrived == PayloadsSent);
            for (uint32 Channel = 0; Channel < ChannelCount; ++Channel)
            {
                INFO("Channel " << Channel);
                std::vector<uint32> Numbers = Arrived[Channel];
                if (Channel == UnreliableChannel)
                {
                    CHECK(std::ranges::adjacent_find(Numbers, std::greater_equal<>()) == Numbers.end());
                    CHECK((Numbers.empty() || Numbers.back() < Sent[Channel]));
                    continue;
                }
                if (Channel == 1)
                {
                    std::ranges::sort(Numbers);
                }
                uint32 Misplaced = 0;
                for (uint32 Index = 0; Index < Numbers.size(); ++Index)
                {
                    Misplaced += Numbers[Index] == Index ? 0 : 1;
                }
                CHECK(Misplaced == 0);
                CHECK(Numbers.size() == Sent[Channel]);
            }
        }
    };

    /** Everything reliable that this side sent has arrived. */
    bool IsEmpty(const NetConnection& t_Connection)
    {
        const auto& Messages = static_cast<const MessageStream&>(t_Connection.Stream(1));
        return Messages.WaitingCount(0) + Messages.WaitingCount(1) + Messages.WaitingCount(3) +
                   static_cast<const BulkStream&>(t_Connection.Stream(2)).WaitingCount() ==
               0;
    }

    /**
     * A server and a client on a network that is bad in a way that comes from the seed, with outages, games that hang
     * and a client that changes its address. Then a good network, on which everything must arrive.
     */
    void Soak(const uint64 t_Seed, const int64 t_BadMs)
    {
        CAPTURE(t_Seed);
        SimRandom Random(t_Seed, SimRandom::StreamOf("NetCoreTests.Soak"));
        const auto Pick = [&Random](const int32 t_Min, const int32 t_Max)
        {
            return static_cast<uint32>(Random.RangeInclusive(t_Min, t_Max));
        };
        NetSimSettings Sim;
        Sim.LagMs = Pick(0, 300);
        Sim.JitterMs = Pick(0, 1) * Pick(0, 200);
        Sim.LossPercent = static_cast<float>(Pick(0, 1) * Pick(0, 35));
        Sim.DuplicatePercent = static_cast<float>(Pick(0, 1) * Pick(0, 50));
        Sim.ReorderPercent = static_cast<float>(Pick(0, 1) * Pick(0, 50));
        Sim.Seed = t_Seed;
        const int64 ServerStepMs = Pick(2, 34);
        const int64 ClientStepMs = Pick(2, 34);
        // The commands must fit into the pipe. Else its queue only grows, and nothing can arrive in time
        const uint32 CommandBytes = static_cast<uint32>(64'000 / Math::Min(ServerStepMs, ClientStepMs));
        Sim.BytesPerSecond = Pick(0, 2) == 0 ? CommandBytes + Pick(16'000, 200'000) : 0;
        CAPTURE(ServerStepMs, ClientStepMs);
        CAPTURE(Sim.LagMs, Sim.JitterMs, Sim.LossPercent, Sim.DuplicatePercent, Sim.ReorderPercent, Sim.BytesPerSecond);

        NetWorld World;
        World.PumpNs = NsPerMs;
        const auto FromServer = std::make_shared<Record>();
        const auto FromClient = std::make_shared<Record>();
        Node& Server = World.AddServer(SoakDesc(FromServer));
        NetDriverDesc ClientDesc = SoakDesc(FromClient);
        ClientDesc.Settings.ConnectTimeoutMs = 60'000;
        Node& Client = World.Add(std::move(ClientDesc), {}, &Sim);
        Server.StepNs = ServerStepMs * NsPerMs;
        Client.StepNs = ClientStepMs * NsPerMs;

        Flow ToServer;
        Flow ToClient;
        ToServer.Seed = t_Seed * 2;
        ToClient.Seed = t_Seed * 2 + 1;
        bool IsSending = true;
        const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
        Client.OnStep = [&]()
        {
            if (Connection->IsOpen())
            {
                ToClient.Receive(*Connection);
                if (IsSending)
                {
                    ToServer.Send(*Connection, Random);
                }
            }
        };
        std::shared_ptr<NetConnection> OnServer;
        Server.OnStep = [&]()
        {
            if (OnServer == nullptr && !Server.Driver->Connections().empty())
            {
                OnServer = Server.Driver->Connections().front();
            }
            if (OnServer != nullptr && OnServer->IsOpen())
            {
                ToServer.Receive(*OnServer);
                if (IsSending)
                {
                    ToClient.Send(*OnServer, Random);
                }
            }
        };

        SimulatedTransport* NewPath = nullptr;
        bool IsOut = false;
        for (Node* const Item : {&Server, &Client})
        {
            Item->Cable->OnSend = [&IsOut](std::vector<uint8>&)
            {
                return !IsOut;
            };
        }
        for (int64 Time = 0; Time < t_BadMs; Time += 500)
        {
            World.Run(500);
            // Never long enough for a timeout
            IsOut = !IsOut && Pick(0, 11) == 0;
            Server.IsGameRunning = !Server.IsGameRunning || Pick(0, 9) != 0;
            Client.IsGameRunning = !Client.IsGameRunning || Pick(0, 9) != 0;
            if (NewPath == nullptr && Time > t_BadMs / 2 && Connection->IsOpen() && Pick(0, 3) == 0)
            {
                auto Moved = std::make_unique<SimulatedTransport>(World.Open(), Sim);
                NewPath = Moved.get();
                Client.Cable->NewPath = std::move(Moved);
            }
        }
        IsOut = false;
        IsSending = false;
        Server.IsGameRunning = true;
        Client.IsGameRunning = true;
        for (uint32 Count = 0; Count < 600; ++Count)
        {
            World.Run(1000);
            if (OnServer != nullptr && IsEmpty(*Connection) && IsEmpty(*OnServer))
            {
                break;
            }
        }

        REQUIRE(OnServer != nullptr);
        CHECK(Connection->IsOpen());
        CHECK(OnServer->IsOpen());
        CHECK(Connection->DisconnectReason() == Reason::None);
        CHECK(OnServer->DisconnectReason() == Reason::None);
        CHECK(Server.Driver->Connections().size() == 1);
        ToServer.Check();
        ToClient.Check();
        CHECK(ToServer.Sent[0] > 0);
        CHECK(ToClient.Sent[0] > 0);
        Connection->Disconnect();
        OnServer->Disconnect();
        World.Run(200);
        CheckReports(*FromServer, *FromClient, true, false);
        CheckReports(*FromClient, *FromServer, true, false);
    }
} // namespace

TEST_CASE("Everything arrives once on any network", "[NetCore][NetProtocol]")
{
    Soak(GENERATE(range(1, 13)), 10'000);
}

// Not in CTest. --rng-seed is the first of the seeds: NetCoreTests "[NetSoak]" --rng-seed 1000
TEST_CASE("Everything arrives once on many networks", "[.][NetSoak]")
{
    for (uint64 Count = 0; Count < 200; ++Count)
    {
        Soak(Catch::getSeed() + Count, 20'000);
    }
}

TEST_CASE("The sequence of the packets goes over the end of 16 bits", "[NetCore][NetProtocol]")
{
    NetWorld World;
    const auto FromServer = std::make_shared<Record>();
    const auto FromClient = std::make_shared<Record>();
    NetDriverDesc Descs[2];
    Descs[0].Streams.push_back(RecorderStream::Describe(FromServer, NetStreamBudget::Always));
    Descs[1].Streams.push_back(RecorderStream::Describe(FromClient, NetStreamBudget::Always));
    NetSimSettings Sim;
    Sim.LagMs = 40;
    Sim.LossPercent = 10;
    Sim.DuplicatePercent = 10;
    Sim.ReorderPercent = 10;
    Node& Server = World.AddServer(std::move(Descs[0]));
    Node& Client = World.Add(std::move(Descs[1]), {}, &Sim);
    Server.StepNs = NsPerMs;
    Client.StepNs = NsPerMs;
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(140'000);
    CHECK(FromClient->Written.size() > 2 * 65536);
    CHECK(Connection->Status() == Status::Connected);
    Connection->Disconnect();
    World.Run(200);
    CheckReports(*FromClient, *FromServer, true);
    CheckReports(*FromServer, *FromClient, true);
}

TEST_CASE("A packet that is very late brings no old message back", "[NetCore][NetProtocol]")
{
    NetWorld World;
    NetDriverDesc Desc;
    Desc.Streams.push_back(MessageStream::Describe("Messages", {NetChannelMode::ReliableOrdered}));
    Desc.Settings.StartBytesPerSecond = Desc.Settings.MaxBytesPerSecond;
    Node& Server = World.AddServer(Desc);
    Node& Client = World.Add(Desc);
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    Client.OnStep = [&]()
    {
        // As many ids as possible in each packet
        while (Connection->IsOpen() && static_cast<MessageStream&>(Connection->Stream(0)).Send(0, {}))
        {
        }
    };
    uint64 Arrived = 0;
    Server.OnStep = [&]()
    {
        NetMessage Message;
        for (const auto& Item : Server.Driver->Connections())
        {
            auto& Messages = static_cast<MessageStream&>(Item->Stream(0));
            while (Messages.Poll(Message))
            {
                ++Arrived;
            }
            // So that each packet is acked at once, and not with the next heartbeat
            static_cast<void>(Messages.Send(0, {}));
        }
    };
    World.Run(500);

    const uint32 Late = GENERATE(60, 126, 127, 128, 129, 200, 250);
    CAPTURE(Late);
    std::vector<uint8> Held;
    uint32 Since = 0;
    Client.Cable->OnSend = [&](std::vector<uint8>& t_Bytes)
    {
        if (Held.empty() && IsType(t_Bytes, NetPacketType::Payload))
        {
            Held = t_Bytes;
            return false;
        }
        if (!Held.empty() && ++Since == Late)
        {
            t_Bytes = Held;
        }
        return true;
    };
    World.Run(10'000);
    CHECK(Since > Late);
    CHECK(Arrived > 100'000);
    CHECK(Connection->Status() == Status::Connected);
}

TEST_CASE("With no timeout, a connection goes on after any stop of one program", "[NetCore][NetProtocol]")
{
    NetWorld World;
    const auto FromServer = std::make_shared<Record>();
    const auto FromClient = std::make_shared<Record>();
    NetDriverDesc Descs[2];
    Descs[0].Streams.push_back(RecorderStream::Describe(FromServer, NetStreamBudget::Always));
    Descs[1].Streams.push_back(RecorderStream::Describe(FromClient, NetStreamBudget::Always));
    Descs[0].Settings.TimeoutMs = 0;
    Descs[1].Settings.TimeoutMs = 0;
    Node& Server = World.AddServer(std::move(Descs[0]));
    Node& Client = World.Add(std::move(Descs[1]));
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(500);
    REQUIRE(Connection->IsOpen());

    // At 100 sim frames per second this is 40000 packets, which is more than half of what 16 bits can tell apart
    World.PumpNs = 5 * NsPerMs;
    Client.IsProgramRunning = false;
    World.Run(400'000);
    Client.IsProgramRunning = true;
    World.Run(2000);
    CHECK(Connection->IsOpen());
    REQUIRE(Server.Driver->Connections().size() == 1);
    const std::size_t Before[] = {FromServer->Read.size(), FromClient->Read.size()};
    World.Run(1000);
    CHECK(FromServer->Read.size() > Before[0] + 50);
    CHECK(FromClient->Read.size() > Before[1] + 50);
    CheckReports(*FromServer, *FromClient, false);
    CheckReports(*FromClient, *FromServer, false);
}

TEST_CASE("A late answer of a try that was cancelled does not end the next connection", "[NetCore][NetProtocol]")
{
    NetWorld World;
    Node& Server = World.AddServer({});
    Node& Client = World.Add({});
    std::vector<uint8> Late;
    Client.Cable->OnSend = [&Late](const std::vector<uint8>& t_Bytes)
    {
        const bool IsAnswer = IsType(t_Bytes, NetPacketType::ChallengeResponse);
        if (IsAnswer)
        {
            Late = t_Bytes;
        }
        return !IsAnswer;
    };
    const auto First = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(50);
    REQUIRE_FALSE(Late.empty());
    First->Disconnect();
    World.Run(20);
    Client.Cable->OnSend = {};
    const auto Second = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(200);
    REQUIRE(Second->Status() == Status::Connected);

    bool IsSent = false;
    Client.Cable->OnSend = [&](std::vector<uint8>& t_Bytes)
    {
        if (!IsSent)
        {
            t_Bytes = Late;
            IsSent = true;
        }
        return true;
    };
    World.Run(3000);
    CHECK(IsSent);
    CHECK(Second->Status() == Status::Connected);
    CHECK(Server.StatusList() == std::vector{Status::Connected});
}

TEST_CASE("A stream that always writes does not starve the others", "[NetCore][NetProtocol]")
{
    NetWorld World;
    NetSimSettings Sim;
    Sim.LagMs = 80;
    Sim.LossPercent = 30;
    // As the commands of a player. At 60 sim frames per second they need more than the smallest budget. The large ones
    // leave no place for a block or a piece in their own packet
    const uint32 Padding = GENERATE(120, 650, 1000, 1130);
    CAPTURE(Padding);
    const auto MakeDesc = [Padding](const std::shared_ptr<Record>& t_Record)
    {
        t_Record->Padding = Padding;
        NetDriverDesc Desc;
        Desc.Streams.push_back(RecorderStream::Describe(t_Record, NetStreamBudget::Always));
        Desc.Streams.push_back(MessageStream::Describe("Messages", {NetChannelMode::ReliableOrdered}));
        Desc.Streams.push_back(BulkStream::Describe("Bulk", BulkDirection::Both));
        return Desc;
    };
    Node& Server = World.AddServer(MakeDesc(std::make_shared<Record>()));
    Node& Client = World.Add(MakeDesc(std::make_shared<Record>()), {}, &Sim);
    Server.StepNs = 16 * NsPerMs;
    Client.StepNs = 16 * NsPerMs;
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(60'000);
    REQUIRE(Connection->IsOpen());
    REQUIRE(Connection->Stats().BudgetBytesPerSecond == NetSettings().MinBytesPerSecond);

    auto& Messages = static_cast<MessageStream&>(Connection->Stream(1));
    auto& Bulk = static_cast<BulkStream&>(Connection->Stream(2));
    // The channel is full
    while (Messages.Send(0, std::vector<uint8>(200)))
    {
    }
    REQUIRE(Bulk.Send(std::vector<uint8>(20'000)));
    const uint64 Before = Connection->StreamStats(1).SentBits + Connection->StreamStats(2).SentBits;
    World.Run(120'000);
    CHECK(Connection->IsOpen());
    CHECK(Messages.WaitingCount(0) == 0);
    CHECK(Bulk.WaitingCount() == 0);
    // But no more than one packet in each quarter of a second
    CHECK(Connection->StreamStats(1).SentBits + Connection->StreamStats(2).SentBits - Before <
          uint64{120 * 4 + 2} * MaxPacketBytes * 8);
}

TEST_CASE("A late answer from the old address does not move a connection back", "[NetCore][NetProtocol]")
{
    NetWorld World;
    Node& Server = World.AddServer({});
    Node& Client = World.Add({});
    std::vector<uint8> Late;
    Client.Cable->OnSend = [&Late](const std::vector<uint8>& t_Bytes)
    {
        if (IsType(t_Bytes, NetPacketType::ChallengeResponse))
        {
            Late = t_Bytes;
        }
        return true;
    };
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(500);
    REQUIRE(Connection->IsOpen());
    REQUIRE_FALSE(Late.empty());
    Client.Cable->OnSend = {};
    const NetEndpoint NewEndpoint{IpAddress::FromV4(10, 0, 0, 7), 4000};
    Client.Cable->NewPath = World.Open(NewEndpoint);
    World.Run(500);
    const auto OnServer = Server.Driver->Connections().front();
    REQUIRE(OnServer->Remote() == NewEndpoint);

    // Only the late answer goes over the old way
    const auto NewPath = std::move(Client.Cable->NewPath);
    bool IsSent = false;
    Client.Cable->OnSend = [&](std::vector<uint8>& t_Bytes)
    {
        t_Bytes = Late;
        return !std::exchange(IsSent, true);
    };
    World.Run(200);
    CHECK(IsSent);
    CHECK(OnServer->Remote() == NewEndpoint);
}

TEST_CASE("A payload arrives also when the messages never end", "[NetCore][NetProtocol]")
{
    NetWorld World;
    NetDriverDesc Desc;
    Desc.Streams.push_back(MessageStream::Describe("Messages", {NetChannelMode::ReliableOrdered}));
    Desc.Streams.push_back(BulkStream::Describe("Bulk", BulkDirection::ToServer));
    Desc.Settings.MaxBytesPerSecond = Desc.Settings.StartBytesPerSecond;
    World.AddServer(Desc);
    Node& Client = World.Add(Desc);
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    Client.OnStep = [&]()
    {
        while (Connection->IsOpen() &&
               static_cast<MessageStream&>(Connection->Stream(0)).Send(0, std::vector<uint8>(1000)))
        {
        }
    };
    World.Run(1000);
    auto& Bulk = static_cast<BulkStream&>(Connection->Stream(1));
    REQUIRE(Bulk.Send(std::vector<uint8>(20'000)));
    World.Run(15'000);
    CHECK(Connection->IsOpen());
    CHECK(Bulk.WaitingCount() == 0);
}

TEST_CASE("A connection of any age can change its address", "[NetCore][NetProtocol]")
{
    NetWorld World;
    NetDriverDesc Desc;
    Desc.Settings.TimeoutMs = 0;
    Node& Server = World.AddServer(Desc);
    Node& Client = World.Add(Desc);
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(500);
    REQUIRE(Connection->IsOpen());

    // The clock of the cookies has 32 bits, which go round after 49.7 days
    constexpr int64 DayMs = 24 * 60 * 60 * 1000;
    const int64 Days = GENERATE(1, 25, 40, 50, 75);
    CAPTURE(Days);
    World.PumpNs = DayMs / 4 * NsPerMs;
    World.Run(Days * DayMs);
    World.PumpNs = NsPerMs;
    const NetEndpoint NewEndpoint{IpAddress::FromV4(10, 0, 0, 7), 4000};
    Client.Cable->NewPath = World.Open(NewEndpoint);
    World.Run(1000);
    REQUIRE(Server.Driver->Connections().size() == 1);
    CHECK(Server.Driver->Connections().front()->Remote() == NewEndpoint);
}

TEST_CASE("Of two tries to reach one server, the newer one stays", "[NetCore][NetProtocol]")
{
    NetWorld World;
    NetDriverDesc Desc;
    Desc.Settings.ConnectTimeoutMs = 3000;
    NetSimSettings Sim;
    Sim.LagMs = GENERATE(0, 50, 150);
    Node& Server = World.AddServer(Desc);
    Node& Client = World.Add(Desc, {}, &Sim);
    CAPTURE(Sim.LagMs);
    std::shared_ptr<NetConnection> First;
    std::shared_ptr<NetConnection> Second;
    SECTION("in the same sim frame, or soon after")
    {
        const int64 Later = GENERATE(0, 20, 70, 160);
        CAPTURE(Later);
        First = Client.Driver->Connect(World.ServerEndpoint());
        World.Run(Later);
        Second = Client.Driver->Connect(World.ServerEndpoint());
        World.Run(1000);
    }
    SECTION("when the first answer is lost")
    {
        uint32 Count = 0;
        Client.Cable->OnSend = [&Count](const std::vector<uint8>& t_Bytes)
        {
            return !IsType(t_Bytes, NetPacketType::ChallengeResponse) || ++Count > 1;
        };
        First = Client.Driver->Connect(World.ServerEndpoint());
        World.Run(20);
        Second = Client.Driver->Connect(World.ServerEndpoint());
        World.Run(2000);
        Client.Cable->OnSend = {};
    }
    SECTION("when the server starts while both ask")
    {
        const int64 Offset = GENERATE(range(0, 250, 25));
        CAPTURE(Offset);
        bool IsUp = false;
        Client.Cable->OnSend = [&IsUp](const std::vector<uint8>&)
        {
            return IsUp;
        };
        First = Client.Driver->Connect(World.ServerEndpoint());
        World.Run(Offset);
        Second = Client.Driver->Connect(World.ServerEndpoint());
        World.Run(600);
        IsUp = true;
        World.Run(1500);
        Client.Cable->OnSend = {};
    }
    SECTION("when the older one is open")
    {
        First = Client.Driver->Connect(World.ServerEndpoint());
        World.Run(1000);
        REQUIRE(First->Status() == Status::Connected);
        // The server cannot see that the client at the new address is the same one. It keeps the old one until the
        // timeout
        if (GENERATE(false, true))
        {
            Client.Cable->NewPath = World.Open();
        }
        Second = Client.Driver->Connect(World.ServerEndpoint());
        World.Run(1000);
    }
    CHECK(First->DisconnectReason() == Reason::LocalRequest);
    CHECK(Second->Status() == Status::Connected);
    // Longer than the timeout: both sides mean the same one
    World.Run(12'000);
    CHECK(Second->Status() == Status::Connected);
    CHECK(Server.Driver->Connections().size() == 1);
}

TEST_CASE("A slow name lookup does not end a newer connection", "[NetCore][NetProtocol]")
{
    NetWorld World;
    Node& Server = World.AddServer({});
    NetDriverDesc Desc;
    const auto IsFound = std::make_shared<std::atomic<bool>>(false);
    Desc.LookupHost = [IsFound](StringView, String&) -> std::vector<IpAddress>
    {
        while (!*IsFound)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return {IpAddress::Loopback()};
    };
    Node& Client = World.Add(std::move(Desc));
    const auto First = Client.Driver->Connect("server.example", NetWorld::ServerPort);
    const auto Second = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(200);
    CHECK(First->Status() == Status::Resolving);
    CHECK(Second->Status() == Status::Connected);
    *IsFound = true;
    // The lookup has a real thread
    for (uint32 Count = 0; Count < 5000 && First->Status() == Status::Resolving; ++Count)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        World.Run(1);
    }
    World.Run(1000);
    CHECK(First->DisconnectReason() == Reason::LocalRequest);
    CHECK(Second->Status() == Status::Connected);
    CHECK(Server.StatusList() == std::vector{Status::Connected});
}

// Not in CTest, because it uses the network of the OS and takes some minutes: NetCoreTests "[NetSoakUdp]"
TEST_CASE("Everything arrives once over real sockets, with real threads", "[.][NetSoakUdp]")
{
    NetSimSettings Sim;
    Sim.LagMs = 60;
    Sim.JitterMs = 30;
    Sim.LossPercent = 10;
    Sim.DuplicatePercent = 10;
    Sim.ReorderPercent = 10;
    Sim.Seed = Catch::getSeed();
    const auto Open = [&Sim](NetDriverDesc t_Desc, const bool t_IsServer)
    {
        UdpSocketDesc Socket;
        Socket.Local.Address = IpAddress::Loopback();
        String Error;
        std::unique_ptr<NetTransport> Transport = UdpTransport::Open(Socket, Error);
        INFO(Error);
        REQUIRE(Transport != nullptr);
        if (!t_IsServer)
        {
            Transport = std::make_unique<SimulatedTransport>(std::move(Transport), Sim);
        }
        t_Desc.AcceptsConnections = t_IsServer;
        std::unique_ptr<NetDriver> Result = NetDriver::Create(std::move(Transport), std::move(t_Desc), Error);
        REQUIRE(Result != nullptr);
        REQUIRE(Result->Start());
        return Result;
    };
    const auto FromServer = std::make_shared<Record>();
    const auto FromClient = std::make_shared<Record>();
    const auto Server = Open(SoakDesc(FromServer), true);
    const auto Client = Open(SoakDesc(FromClient), false);
    const auto Connection = Client->Connect(Server->LocalEndpoint());
    std::shared_ptr<NetConnection> OnServer;
    SimRandom Random(Catch::getSeed(), 0);
    Flow ToServer;
    Flow ToClient;
    ToServer.Seed = 1;
    ToClient.Seed = 2;
    bool IsDone = false;
    for (uint32 Step = 0; Step < 60'000 && !IsDone; ++Step)
    {
        Server->Receive();
        Client->Receive();
        if (OnServer == nullptr && !Server->Connections().empty())
        {
            OnServer = Server->Connections().front();
        }
        if (OnServer != nullptr && OnServer->IsOpen() && Connection->IsOpen())
        {
            ToServer.Receive(*OnServer);
            ToClient.Receive(*Connection);
            if (Step < 1000)
            {
                ToServer.Send(*Connection, Random);
                ToClient.Send(*OnServer, Random);
            }
            IsDone = Step >= 1000 && IsEmpty(*Connection) && IsEmpty(*OnServer);
        }
        Server->Send();
        Client->Send();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    REQUIRE(OnServer != nullptr);
    CHECK(IsDone);
    CHECK(Connection->IsOpen());
    CHECK(OnServer->IsOpen());
    // An ack can be here before the other side has read the packet
    Server->Receive();
    Client->Receive();
    ToServer.Receive(*OnServer);
    ToClient.Receive(*Connection);
    CHECK(ToServer.Sent[0] > 100);
    ToServer.Check();
    ToClient.Check();
    Connection->Disconnect();
    OnServer->Disconnect();
    for (uint32 Step = 0; Step < 100 && (Connection->IsOpen() || OnServer->IsOpen()); ++Step)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        Server->Receive();
        Client->Receive();
    }
    CheckReports(*FromServer, *FromClient, true, false);
    CheckReports(*FromClient, *FromServer, true, false);
}
