#include "BitReader.h"
#include "BitWriter.h"
#include "BulkStream.h"
#include "MathUtils.h"
#include "MessageStream.h"
#include "NetDriver.h"
#include "NetDriverTestUtils.h"
#include "NetPacket.h"
#include "PlatformTime.h"
#include "UdpTransport.h"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <tuple>
#include <vector>

// What the network code costs. Not a pass or fail: NetCoreTests "[NetCost]" in a Release build prints it. The time is
// virtual and the sockets are real, so each run does the same work.

using namespace Fling;

namespace
{
    using CostClock = std::chrono::steady_clock;

    int64 NsSince(const CostClock::time_point t_Start)
    {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(CostClock::now() - t_Start).count();
    }

    int64 Median(std::vector<int64>& t_Values)
    {
        const auto Middle = t_Values.begin() + static_cast<std::ptrdiff_t>(t_Values.size() / 2);
        std::ranges::nth_element(t_Values, Middle);
        return *Middle;
    }

    /** The time of one sim frame of a server, in ns. */
    struct ServerCost
    {
        std::vector<int64> Pump;
        std::vector<int64> Receive;
        std::vector<int64> Send;
    };

    void MeasureServer(const uint32 t_Clients, const uint32 t_StateBytes, const uint32 t_BulkBytes)
    {
        PlatformTime::ScopedVirtualClock Clock{1'000'000'000};
        NetDriverDesc Desc;
        Desc.Streams.push_back(MessageStream::Describe("State", {NetChannelMode::Unreliable}));
        Desc.Streams.push_back(MessageStream::Describe("Events", {NetChannelMode::ReliableOrdered}));
        Desc.Streams.push_back(BulkStream::Describe("Bulk", BulkDirection::ToClient));
        NetDriverDesc ServerDesc = Desc;
        ServerDesc.AcceptsConnections = true;
        ServerDesc.MaxConnections = t_Clients;
        ServerDesc.MaxConnectionsPerAddress = t_Clients;
        String Error;
        const auto Open = [&Error](const NetDriverDesc& t_Desc)
        {
            return NetDriver::Create(UdpTransport::Open({.Local = {IpAddress::Loopback(), 0}}, Error), t_Desc, Error);
        };
        const auto Server = Open(ServerDesc);
        REQUIRE(Server != nullptr);
        std::vector<std::unique_ptr<NetDriver>> Clients;

        ServerCost Cost;
        uint32 Arrived = 0;
        const std::vector<uint8> State(t_StateBytes, 7);
        const std::vector<uint8> Small(40, 9);
        constexpr uint32 WarmSteps = 600;
        constexpr uint32 Steps = 3000;
        for (uint32 Step = 0; Step < WarmSteps + Steps; ++Step)
        {
            // Not all at once: a server takes only some new connections in a second from one network
            if (Clients.size() < t_Clients && Step % 8 == 0)
            {
                Clients.push_back(Open(Desc));
                REQUIRE(Clients.back() != nullptr);
                Clients.back()->Connect(Server->LocalEndpoint());
            }
            Clock.Clock().Advance(16'666'667);
            for (const auto& Client : Clients)
            {
                Client->Pump();
                Client->Receive();
                NetEvent Event;
                while (Client->PollEvent(Event))
                {
                }
                for (const auto& Item : Client->Connections())
                {
                    NetMessage Message;
                    std::vector<uint8> Payload;
                    std::ignore = static_cast<MessageStream&>(Item->Stream(0)).Send(0, Small);
                    while (static_cast<MessageStream&>(Item->Stream(0)).Poll(Message))
                    {
                        ++Arrived;
                    }
                    while (static_cast<MessageStream&>(Item->Stream(1)).Poll(Message) ||
                           static_cast<BulkStream&>(Item->Stream(2)).Poll(Payload))
                    {
                    }
                }
                Client->Send();
                Client->Pump();
            }

            auto Start = CostClock::now();
            Server->Pump();
            int64 PumpNs = NsSince(Start);
            Start = CostClock::now();
            Server->Receive();
            const int64 ReceiveNs = NsSince(Start);
            NetEvent Event;
            while (Server->PollEvent(Event))
            {
            }
            const auto Connections = Server->Connections();
            for (const auto& Item : Connections)
            {
                NetMessage Message;
                while (static_cast<MessageStream&>(Item->Stream(0)).Poll(Message))
                {
                }
                std::ignore = static_cast<MessageStream&>(Item->Stream(0)).Send(0, State);
                if (Step % 20 == 0)
                {
                    std::ignore = static_cast<MessageStream&>(Item->Stream(1)).Send(0, Small);
                }
                if (t_BulkBytes > 0 && Step % 60 == 0)
                {
                    std::ignore = static_cast<BulkStream&>(Item->Stream(2)).Send(std::vector<uint8>(t_BulkBytes));
                }
            }
            Start = CostClock::now();
            Server->Send();
            const int64 SendNs = NsSince(Start);
            Start = CostClock::now();
            Server->Pump();
            PumpNs += NsSince(Start);
            if (Step >= WarmSteps)
            {
                Cost.Pump.push_back(PumpNs);
                Cost.Receive.push_back(ReceiveNs);
                Cost.Send.push_back(SendNs);
            }
        }
        REQUIRE(Server->Connections().size() == t_Clients);
        REQUIRE(Arrived > t_Clients * Steps / 2);
        const auto PerClient = [t_Clients](std::vector<int64>& t_Values)
        {
            return Median(t_Values) / t_Clients;
        };
        const int64 Pump = PerClient(Cost.Pump);
        const int64 Receive = PerClient(Cost.Receive);
        const int64 Send = PerClient(Cost.Send);
        WARN(t_Clients << " clients, " << t_StateBytes << " B of state, " << t_BulkBytes
                       << " B/s of bulk. For each client and sim frame, in ns: net thread " << Pump << ", Receive "
                       << Receive << ", Send " << Send << ", all " << Pump + Receive + Send);
    }

    template <typename WorkFn>
    double NsPerCall(WorkFn&& t_Work)
    {
        constexpr int Calls = 20'000;
        double Best = 1e18;
        for (int Round = 0; Round < 20; ++Round)
        {
            const auto Start = CostClock::now();
            for (int Call = 0; Call < Calls; ++Call)
            {
                t_Work();
            }
            Best = Math::Min(Best, static_cast<double>(NsSince(Start)) / Calls);
        }
        return Best;
    }
} // namespace

TEST_CASE("The cost of a server", "[.][NetCost]")
{
    MeasureServer(32, 300, 0);
    MeasureServer(32, 1000, 0);
    MeasureServer(32, 300, 30'000);
}

TEST_CASE("The cost of bits", "[.][NetCost]")
{
    std::vector<uint8> Memory(1200);
    std::vector<uint8> Data(1000, 5);
    uint64 Sum = 0;
    for (const uint32 Offset : {0u, 3u})
    {
        const double Write = NsPerCall(
            [&]()
            {
                BitWriter Out(Memory);
                Out.Bits(1, Offset);
                Out.Bytes(Data);
                Sum += Out.BitCount();
            });
        const double Read = NsPerCall(
            [&]()
            {
                BitReader In(Memory);
                Sum += In.Bits(Offset);
                In.Bytes(Data);
                Sum += Data[17];
            });
        WARN("1000 bytes at bit " << Offset << ": write " << Write << " ns, read " << Read << " ns");
    }
    const double WriteSmall = NsPerCall(
        [&]()
        {
            BitWriter Out(Memory);
            for (uint32 Count = 0; Count < 100; ++Count)
            {
                Out.Bits(Count, 1 + Count % 32);
            }
            Sum += Out.BitCount();
        });
    const double ReadSmall = NsPerCall(
        [&]()
        {
            BitReader In(Memory);
            for (uint32 Count = 0; Count < 100; ++Count)
            {
                Sum += In.Bits(1 + Count % 32);
            }
        });
    WARN("100 numbers of 1 to 32 bits: write " << WriteSmall << " ns, read " << ReadSmall << " ns");
    CHECK(Sum != 0);
}

TEST_CASE("The cost of a flood", "[.][NetCost]")
{
    // What anybody can make a server do, with no connection and with a false address
    for (const uint32 Clients : {1u, 400u})
    {
        NetTest::NetWorld World;
        NetDriverDesc Desc;
        Desc.MaxConnections = Clients;
        NetTest::Node& Server = World.AddServer(Desc);
        std::vector<uint8> Request;
        for (uint32 Index = 0; Index < Clients; ++Index)
        {
            const IpAddress Address =
                IpAddress::FromV4(50, 1, static_cast<uint8>(Index), static_cast<uint8>(Index >> 8));
            NetTest::Node& Client = World.Add({}, {Address, 5000});
            Client.Cable->OnSend = [&Request](const std::span<const uint8> t_Bytes)
            {
                if (t_Bytes[0] == static_cast<uint8>(NetPacketType::ConnectRequest))
                {
                    Request.assign(t_Bytes.begin(), t_Bytes.end());
                }
                return true;
            };
            Client.Driver->Connect(World.ServerEndpoint());
        }
        World.Run(300);
        REQUIRE(Server.Driver->Connections().size() == Clients);

        std::vector<uint8> Unknown(200, 1);
        Unknown[0] = static_cast<uint8>(NetPacketType::Payload);
        const auto Liar = World.Open({IpAddress::FromV4(60, 1, 1, 1), 1});
        const auto Measure = [&](std::vector<uint8>& t_Bytes, const uint32 t_Count)
        {
            std::vector<int64> Times;
            for (uint32 Round = 0; Round < 200; ++Round)
            {
                for (uint32 Count = 0; Count < t_Count; ++Count)
                {
                    const Datagram Item{World.ServerEndpoint(), t_Bytes};
                    SocketResult Result = SocketResult::Ok;
                    Liar->Send({&Item, 1}, Result);
                }
                const auto Start = CostClock::now();
                Server.Driver->Pump();
                Times.push_back(NsSince(Start));
            }
            return Median(Times);
        };
        const int64 Empty = Measure(Unknown, 0);
        WARN(Clients << " clients. For each false packet, in ns: request " << (Measure(Request, 1000) - Empty) / 1000
                     << ", packet of no connection " << (Measure(Unknown, 1000) - Empty) / 1000);
    }
}
