#include "Profiler.h"

#if WITH_PROFILER

#include "BulkStream.h"
#include "MessageStream.h"
#include "NetDriverTestUtils.h"
#include "Profiling/ProfileCapture.h"
#include "Profiling/ProfilerBackend.h"
#include "UdpTransport.h"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <thread>
#include <tuple>

using namespace Fling;
using namespace Fling::NetTest;

namespace
{
    /** A capture of the network in the temporary folder. */
    class NetCapture
    {
    public:
        explicit NetCapture(const StringView t_Name)
            : m_Path(PathToUtf8(std::filesystem::temp_directory_path() / ("fling_" + String(t_Name) + ".flingprof")))
        {
            Profiler::SetRecordNetwork(true);
            REQUIRE_FALSE(Profiler::StartCapture(m_Path).empty());
            Profiler::SetRecordNetwork(false);
        }

        ~NetCapture()
        {
            Profiler::StopCapture();
            String Ignored;
            ProfilerBackend::WaitForCapture(Ignored);
            std::error_code Error;
            std::filesystem::remove(PathFromUtf8(m_Path), Error);
        }

        ProfileCapture Load()
        {
            Profiler::StopCapture();
            String Error;
            REQUIRE(ProfilerBackend::WaitForCapture(Error));
            ProfileCapture Capture;
            REQUIRE(ProfileCapture::Load(m_Path, Capture, Error));
            REQUIRE(Capture.DroppedEvents() == 0);
            return Capture;
        }

    private:
        String m_Path;
    };

    /** World.Run, but the capture loses no event: the time here is not real, so the writer must get time to follow. */
    void RunRecorded(NetWorld& t_World, const int64 t_Ms)
    {
        constexpr int64 PartMs = 500;
        for (int64 Done = 0; Done < t_Ms; Done += PartMs)
        {
            t_World.Run(std::min(PartMs, t_Ms - Done));
            ProfilerBackend::FlushCapture();
        }
    }

    const ProfileNetStats::Stream& StreamOf(const ProfileNetStats& t_Net, const StringView t_Name)
    {
        const auto Found = std::ranges::find(t_Net.Streams, t_Name, &ProfileNetStats::Stream::Name);
        REQUIRE(Found != t_Net.Streams.end());
        return *Found;
    }
} // namespace

TEST_CASE("A profile capture has the traffic of the connections", "[NetCore][NetProfile]")
{
    NetCapture File("net_traffic");
    std::array<std::shared_ptr<NetConnection>, 2> Ends;
    uint64 WireBytes = 0;
    uint64 WirePackets = 0;
    {
        NetWorld World;
        NetDriverDesc Desc;
        Desc.Streams.push_back(MessageStream::Describe("Messages", {NetChannelMode::ReliableOrdered}));
        Desc.Streams.push_back(BulkStream::Describe("Bulk", BulkDirection::ToServer));
        NetSimSettings Sim;
        Sim.LagMs = 60;
        Sim.LossPercent = 10;
        Node& Server = World.AddServer(Desc);
        Node& Client = World.Add(Desc, {}, &Sim);
        const auto CountAll = [&](const std::vector<uint8>& t_Bytes)
        {
            WireBytes += t_Bytes.size() + ProfileNetStats::UdpHeaderBytes;
            ++WirePackets;
            return true;
        };
        Server.Cable->OnSend = CountAll;
        Client.Cable->OnSend = CountAll;
        Ends[0] = Client.Driver->Connect(World.ServerEndpoint());
        REQUIRE(static_cast<BulkStream&>(Ends[0]->Stream(1)).Send(std::vector<uint8>(100'000)));
        Client.OnStep = [&]()
        {
            std::ignore = static_cast<MessageStream&>(Ends[0]->Stream(0)).Send(0, std::vector<uint8>(20));
        };
        RunRecorded(World, 10'000);
        REQUIRE(Ends[0]->IsOpen());
        Ends[1] = Server.Driver->Connections().front();
        Server.Cable->OnSend = {};
        Client.Cable->OnSend = {};
        // What the drivers say at their end is not counted here, so the capture ends first
        const ProfileCapture Capture = File.Load();
        const ProfileNetStats Net = ProfileNetwork(Capture);

        CHECK(Net.Sent.Packets == WirePackets);
        CHECK(Net.Sent.Bytes == WireBytes);
        CHECK(Net.SentByType.contains("ConnectRequest"));
        CHECK(Net.SentByType.contains("Payload"));
        // The same numbers as the streams have
        for (uint32 Index = 0; Index < 2; ++Index)
        {
            const ProfileNetStats::Stream& Stream = StreamOf(Net, Index == 0 ? "Messages" : "Bulk");
            uint64 Sent = 0;
            uint64 Received = 0;
            uint64 Resent = 0;
            for (const auto& End : Ends)
            {
                Sent += End->StreamStats(Index).SentBits;
                Received += End->StreamStats(Index).ReceivedBits;
                Resent += End->StreamStats(Index).ResentBits;
            }
            CHECK(Stream.SentBits == Sent);
            CHECK(Stream.ReceivedBits == Received);
            CHECK(Stream.ResentBits == Resent);
            CHECK(Stream.ResentBits > 0);
            CHECK(Stream.LostBits > 0);
            CHECK(Stream.ResentBits < Stream.SentBits / 2);
        }
        // What is sent again was sent before: 100000 bytes and the numbers of each block
        const ProfileNetStats::Stream& Bulk = StreamOf(Net, "Bulk");
        CHECK(Bulk.SentBits - Bulk.ResentBits > 100'000 * 8);
        CHECK(Bulk.SentBits - Bulk.ResentBits < 103'000 * 8);

        CHECK(Net.LossPercent() > 4.0);
        CHECK(Net.LossPercent() < 18.0);
        CHECK(Net.RoundTrip.Count > 100);
        CHECK(Net.RoundTrip.P50Ms > 55.0);
        CHECK(Net.RoundTrip.P50Ms < 75.0);
        CHECK(Net.WaitToSend.Count > 100);
        CHECK(Net.WaitToRead.Count > 100);
        REQUIRE(Net.Links.size() == 2);
        CHECK(Net.Links[0].IsIncoming != Net.Links[1].IsIncoming);
        CHECK(Net.Links[0].AverageBudget > 0.0);
        REQUIRE_FALSE(Net.Threads.empty());
        CHECK(Net.Threads[0].StreamNs > 0);
        CHECK(Net.Threads[0].SocketNs > 0);
        CHECK(Net.Threads[0].BusyNs > Net.Threads[0].StreamNs + Net.Threads[0].SocketNs);
    }
}

TEST_CASE("A profile capture says why a packet was not used", "[NetCore][NetProfile]")
{
    NetCapture File("net_refused");
    NetWorld World;
    NetSimSettings Sim;
    Sim.DuplicatePercent = 50;
    Node& Server = World.AddServer({});
    Node& Client = World.Add({}, {}, &Sim);
    Client.Driver->Connect(World.ServerEndpoint());
    RunRecorded(World, 3000);
    Client.Driver.reset();
    RunRecorded(World, 3000);
    const ProfileNetStats Net = ProfileNetwork(File.Load());
    CHECK(Server.Driver->Connections().empty());
    REQUIRE(Net.Refused.contains("Duplicate"));
    CHECK(Net.Refused.at("Duplicate").Packets > 5);
    // The goodbye comes three times
    CHECK(Net.Refused.contains("UnknownConnection"));
}

TEST_CASE("A profile capture says why a connection ended", "[NetCore][NetProfile]")
{
    NetCapture File("net_ended");
    NetWorld World;
    NetDriverDesc Desc;
    Desc.Streams.push_back(MessageStream::Describe("Messages", {NetChannelMode::ReliableOrdered}));
    Node& Server = World.AddServer(Desc);
    Node& Client = World.Add(Desc);
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    RunRecorded(World, 1000);
    REQUIRE(Connection->IsOpen());
    REQUIRE(static_cast<MessageStream&>(Connection->Stream(0)).Send(0, std::vector<uint8>(20)));
    const auto Cut = [](std::vector<uint8>&)
    {
        return false;
    };
    Server.Cable->OnSend = Cut;
    Client.Cable->OnSend = Cut;
    RunRecorded(World, 15'000);
    REQUIRE(Connection->DisconnectReason() == NetDisconnectReason::TimedOut);
    const ProfileNetStats Net = ProfileNetwork(File.Load());
    REQUIRE(Net.Links.size() == 2);
    for (const ProfileNetStats::Link& Link : Net.Links)
    {
        CHECK(Link.EndedFor == "TimedOut");
        CHECK(Link.Unanswered > 10);
        CHECK(Link.Seconds < 15.0);
    }
}

TEST_CASE("A profile capture says why a handshake was refused", "[NetCore][NetProfile]")
{
    NetCapture File("net_handshake");
    NetWorld World;
    World.AddServer({});
    Node& Client = World.Add({});
    Client.Cable->OnSend = [](std::vector<uint8>& t_Bytes)
    {
        // The size is wrong, and then the cookie
        if (t_Bytes[0] == static_cast<uint8>(NetPacketType::ConnectRequest))
        {
            static uint32 s_Count = 0;
            t_Bytes.resize(++s_Count == 1 ? 50 : t_Bytes.size());
        }
        else if (t_Bytes[0] == static_cast<uint8>(NetPacketType::ChallengeResponse))
        {
            t_Bytes[15] ^= 1;
        }
        return true;
    };
    Client.Driver->Connect(World.ServerEndpoint());
    RunRecorded(World, 2000);
    const ProfileCapture Capture = File.Load();
    const ProfileNetStats Net = ProfileNetwork(Capture);
    REQUIRE(Net.Refused.contains("Malformed"));
    CHECK(Net.Refused.at("Malformed").Packets == 1);
    CHECK(Net.Refused.contains("BadCookie"));
    const auto Packets = ProfileNetPackets(Capture, 0, 0, Capture.DurationNs);
    CHECK(std::ranges::count(Packets, "BadCookie", &ProfileNetPacket::Reason) ==
          static_cast<std::ptrdiff_t>(Net.Refused.at("BadCookie").Packets));
}

TEST_CASE("A capture without the network has no scope for each packet", "[NetCore][NetProfile]")
{
    const String Path = PathToUtf8(std::filesystem::temp_directory_path() / "fling_net_off.flingprof");
    REQUIRE_FALSE(Profiler::StartCapture(Path).empty());
    {
        NetWorld World;
        NetDriverDesc Desc;
        Desc.Streams.push_back(MessageStream::Describe("Quiet", {NetChannelMode::Unreliable}));
        World.AddServer(Desc);
        World.Add(Desc).Driver->Connect(World.ServerEndpoint());
        RunRecorded(World, 200);
    }
    Profiler::StopCapture();
    String Error;
    REQUIRE(ProfilerBackend::WaitForCapture(Error));
    ProfileCapture Capture;
    REQUIRE(ProfileCapture::Load(Path, Capture, Error));
    std::error_code Ignored;
    std::filesystem::remove(PathFromUtf8(Path), Ignored);
    CHECK_FALSE(Capture.HasNetwork);
    CHECK(Capture.Find("Net.Write Quiet").empty());
    CHECK(Capture.Find("Net.SocketSend").empty());
    CHECK(Capture.Find("Net.SocketReceive").empty());
    CHECK(Capture.Find("Net.SocketWake").empty());
    CHECK_FALSE(Capture.Find("NetHost.Pump").empty());
}

// An example to look at: NetCoreTests "[NetProfileExample]", and then FlingProf net on the file that it names. A server
// with 16 clients on localhost, in real time, with 60 ms of lag and 2% loss.
TEST_CASE("Make an example capture of the network", "[.][NetProfileExample]")
{
    NetDriverDesc Desc;
    Desc.Streams.push_back(MessageStream::Describe("Commands", {NetChannelMode::Unreliable}));
    Desc.Streams.push_back(MessageStream::Describe("Events", {NetChannelMode::ReliableOrdered}));
    Desc.Streams.push_back(BulkStream::Describe("LateJoin", BulkDirection::ToClient));
    String Error;
    NetDriverDesc ServerDesc = Desc;
    ServerDesc.AcceptsConnections = true;
    ServerDesc.MaxConnections = 16;
    ServerDesc.MaxConnectionsPerAddress = 16;
    const auto Server =
        NetDriver::Create(UdpTransport::Open({.Local = {IpAddress::Loopback(), 0}}, Error), ServerDesc, Error);
    REQUIRE(Server != nullptr);
    REQUIRE(Server->Start());
    const String Path = PathToUtf8(std::filesystem::temp_directory_path() / "fling_net_example.flingprof");
    Profiler::SetRecordNetwork(std::getenv("FLING_NET_EXAMPLE_OFF") == nullptr);
    REQUIRE_FALSE(Profiler::StartCapture(Path).empty());
    Profiler::SetRecordNetwork(false);

    std::vector<std::unique_ptr<NetDriver>> Clients;
    for (uint32 Count = 0; Count < 16; ++Count)
    {
        NetSimSettings Sim;
        Sim.LagMs = 60;
        Sim.JitterMs = 5;
        Sim.LossPercent = 2;
        Sim.Seed = Count + 1;
        Clients.push_back(NetDriver::Create(
            std::make_unique<SimulatedTransport>(UdpTransport::Open({.Local = {IpAddress::Loopback(), 0}}, Error), Sim),
            Desc,
            Error));
        REQUIRE(Clients.back()->Start());
        Clients.back()->Connect(Server->LocalEndpoint());
    }
    auto Next = std::chrono::steady_clock::now();
    for (uint32 Step = 0; Step < 600; ++Step)
    {
        NetMessage Message;
        std::vector<uint8> Payload;
        for (const auto& Client : Clients)
        {
            Client->Receive();
            for (const auto& Item : Client->Connections())
            {
                auto& Commands = static_cast<MessageStream&>(Item->Stream(0));
                std::ignore = Commands.Send(0, std::vector<uint8>(40));
                while (Commands.Poll(Message) || static_cast<MessageStream&>(Item->Stream(1)).Poll(Message) ||
                       static_cast<BulkStream&>(Item->Stream(2)).Poll(Payload))
                {
                }
            }
            Client->Send();
        }
        Server->Receive();
        NetEvent Event;
        while (Server->PollEvent(Event))
        {
            if (Event.Status == NetConnectionStatus::Connected)
            {
                std::ignore = static_cast<BulkStream&>(Event.Connection->Stream(2)).Send(std::vector<uint8>(100'000));
            }
        }
        for (const auto& Item : Server->Connections())
        {
            while (static_cast<MessageStream&>(Item->Stream(0)).Poll(Message))
            {
            }
            std::ignore = static_cast<MessageStream&>(Item->Stream(0)).Send(0, std::vector<uint8>(300));
            if (Step % 20 == 0)
            {
                std::ignore = static_cast<MessageStream&>(Item->Stream(1)).Send(0, std::vector<uint8>(60));
            }
        }
        Server->Send();
        Next += std::chrono::microseconds(16'667);
        std::this_thread::sleep_until(Next);
    }
    Profiler::StopCapture();
    REQUIRE(ProfilerBackend::WaitForCapture(Error));
    WARN("Made " << Path);
}

#endif // WITH_PROFILER
