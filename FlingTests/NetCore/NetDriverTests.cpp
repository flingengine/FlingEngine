#include "BulkStream.h"
#include "Misc/CommandLine.h"
#include "NetDriverTestUtils.h"
#include "NetPacket.h"
#include "SimRandom.h"

#include <algorithm>
#include <array>
#include <catch2/catch_all.hpp>
#include <chrono>
#include <numeric>
#include <thread>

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

    NetDriverDesc RecorderDesc(const std::shared_ptr<Record>& t_Record)
    {
        NetDriverDesc Desc;
        Desc.Streams.push_back(RecorderStream::Describe(t_Record));
        return Desc;
    }

    std::shared_ptr<Record> SilentRecord()
    {
        auto Result = std::make_shared<Record>();
        Result->IsSilent = true;
        return Result;
    }

    std::vector<uint8> NumberMessage(const uint32 t_Number, const std::size_t t_Size)
    {
        std::vector<uint8> Bytes(Math::Max<std::size_t>(t_Size, 4));
        for (std::size_t Index = 0; Index < Bytes.size(); ++Index)
        {
            Bytes[Index] = static_cast<uint8>(Index < 4 ? t_Number >> (8 * Index) : t_Number * 7 + Index);
        }
        return Bytes;
    }

    uint32 NumberOf(const NetMessage& t_Message)
    {
        uint32 Result = 0;
        for (uint32 Index = 0; Index < 4; ++Index)
        {
            Result |= static_cast<uint32>(t_Message.Bytes.at(Index)) << (8 * Index);
        }
        return Result;
    }
} // namespace

TEST_CASE("A client connects and leaves", "[NetCore][NetDriver]")
{
    NetWorld World;
    NetDriverDesc ServerDesc;
    ServerDesc.SessionFacts = {1, 2, 3};
    Node& Server = World.AddServer(ServerDesc);
    Node& Client = World.Add({});
    const std::shared_ptr<NetConnection> Connection = Client.Driver->Connect(World.ServerEndpoint());
    CHECK(Connection->Status() == Status::Connecting);
    World.Run(100);

    REQUIRE(Connection->Status() == Status::Connected);
    CHECK(Connection->IsOpen());
    CHECK_FALSE(Connection->IsIncoming());
    CHECK(Connection->Remote() == World.ServerEndpoint());
    CHECK(std::ranges::equal(Connection->SessionFacts(), ServerDesc.SessionFacts));
    CHECK(Client.StatusList() == std::vector{Status::Connecting, Status::Connected});
    CHECK(Server.StatusList() == std::vector{Status::Connected});
    REQUIRE(Server.Driver->Connections().size() == 1);
    const std::shared_ptr<NetConnection> OnServer = Server.Driver->Connections().front();
    CHECK(OnServer->IsIncoming());
    CHECK(OnServer->Remote() == Client.Driver->LocalEndpoint());

    SECTION("the client asks")
    {
        Connection->Disconnect();
        CHECK(Connection->Status() == Status::Connected);
        World.Run(100);
        CHECK(Connection->Status() == Status::Disconnected);
        CHECK(Connection->DisconnectReason() == Reason::LocalRequest);
        CHECK(OnServer->DisconnectReason() == Reason::RemoteRequest);
        CHECK(Server.Driver->Connections().empty());
    }

    SECTION("the program of the client ends")
    {
        Client.Driver.reset();
        CHECK(Connection->Status() == Status::Disconnected);
        Connection->Disconnect();
        World.Run(50);
        CHECK(OnServer->DisconnectReason() == Reason::RemoteRequest);
    }

    SECTION("the server kicks, and two of the three packets are lost")
    {
        uint32 Count = 0;
        Server.Cable->OnSend = [&Count](const std::span<const uint8> t_Bytes)
        {
            return !IsType(t_Bytes, NetPacketType::Disconnect) || ++Count == 3;
        };
        // 254 bytes, and then a character of two
        const String Text = String(254, 'x') + "\xC3\xA9";
        OnServer->Disconnect(Reason::Kicked, Text);
        World.Run(300);
        CHECK(Count == 3);
        CHECK(OnServer->DisconnectReason() == Reason::Kicked);
        CHECK(Connection->DisconnectReason() == Reason::Kicked);
        CHECK(Connection->DisconnectText() == String(254, 'x'));
    }

    SECTION("it can connect again")
    {
        Connection->Disconnect();
        World.Run(100);
        const std::shared_ptr<NetConnection> Second = Client.Driver->Connect(World.ServerEndpoint());
        World.Run(100);
        CHECK(Second->Status() == Status::Connected);
        CHECK(Server.Driver->Connections().size() == 1);
    }

    SECTION("the client starts again on the same port, and the server was not told")
    {
        const NetEndpoint Local = Client.Driver->LocalEndpoint();
        Client.Cable->OnSend = [](std::span<const uint8>)
        {
            return false;
        };
        Client.Driver.reset();
        Node& Again = World.Add({}, Local);
        const std::shared_ptr<NetConnection> Second = Again.Driver->Connect(World.ServerEndpoint());
        World.Run(100);
        CHECK(Second->Status() == Status::Connected);
        CHECK(OnServer->DisconnectReason() == Reason::RemoteRequest);
        CHECK(Server.Driver->Connections().size() == 1);
    }
}

TEST_CASE("Why a connection is refused", "[NetCore][NetDriver]")
{
    NetWorld World;

    SECTION("nobody is there")
    {
        Node& Client = World.Add({});
        const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
        World.Run(4980);
        CHECK(Connection->Status() == Status::Connecting);
        World.Run(40);
        CHECK(Connection->DisconnectReason() == Reason::NoAnswer);
        CHECK(Client.StatusList() == std::vector{Status::Connecting, Status::Disconnected});
    }

    SECTION("the other side accepts nobody")
    {
        World.Add({}, World.ServerEndpoint());
        Node& Client = World.Add({});
        const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
        World.Run(5050);
        CHECK(Connection->DisconnectReason() == Reason::NoAnswer);
    }

    SECTION("the server is full")
    {
        NetDriverDesc Desc;
        Desc.MaxConnections = 1;
        Node& Server = World.AddServer(Desc);
        Node& First = World.Add({});
        Node& Second = World.Add({});
        const auto A = First.Driver->Connect(World.ServerEndpoint());
        World.Run(50);
        const auto B = Second.Driver->Connect(World.ServerEndpoint());
        World.Run(50);
        CHECK(A->Status() == Status::Connected);
        CHECK(B->DisconnectReason() == Reason::ServerFull);
        CHECK(Server.Driver->Connections().size() == 1);
    }

    SECTION("too many from one address")
    {
        NetDriverDesc Desc;
        Desc.MaxConnectionsPerAddress = 2;
        World.AddServer(Desc);
        std::vector<std::shared_ptr<NetConnection>> All;
        for (uint32 Index = 0; Index < 3; ++Index)
        {
            All.push_back(World.Add({}).Driver->Connect(World.ServerEndpoint()));
            World.Run(50);
        }
        All.push_back(World.Add({}, {IpAddress::FromV4(10, 0, 0, 1), 5000}).Driver->Connect(World.ServerEndpoint()));
        World.Run(50);
        CHECK(All[1]->Status() == Status::Connected);
        CHECK(All[2]->DisconnectReason() == Reason::ServerFull);
        CHECK(All[3]->Status() == Status::Connected);
    }

    SECTION("another build")
    {
        Node& Server = World.AddServer(RecorderDesc(SilentRecord()));
        NetDriverDesc Desc;
        bool IsOldVersion = false;
        SECTION("with another stream")
        {
            Desc.Streams.push_back(BulkStream::Describe("Recorder", BulkDirection::Both));
        }
        SECTION("with another schema")
        {
            Desc = RecorderDesc(SilentRecord());
            Desc.Schema = 1;
        }
        SECTION("with no stream")
        {
        }
        SECTION("with another version of the protocol")
        {
            Desc = RecorderDesc(SilentRecord());
            IsOldVersion = true;
        }
        Node& Client = World.Add(Desc);
        Client.Cable->OnSend = [IsOldVersion](std::vector<uint8>& t_Bytes)
        {
            // After the type and the magic number
            t_Bytes[5] = static_cast<uint8>(t_Bytes[5] + (IsOldVersion ? 1 : 0));
            return true;
        };
        const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
        World.Run(50);
        CHECK(Connection->DisconnectReason() == Reason::VersionMismatch);
        CHECK(Server.Events.empty());
    }
}

TEST_CASE("A driver looks up host names", "[NetCore][NetDriver]")
{
    NetWorld World;
    World.AddServer({});
    NetDriverDesc Desc;
    Desc.LookupHost = [&World](const StringView t_Host, String& t_OutError) -> std::vector<IpAddress>
    {
        if (t_Host != "game.test")
        {
            t_OutError = "no such host";
            return {};
        }
        // Nobody answers at the first one
        return {IpAddress::FromV4(10, 9, 9, 9), World.ServerEndpoint().Address};
    };
    Node& Client = World.Add(Desc);
    // The lookup has a real thread, and the clock does not wait for it
    const auto WaitWhileResolving = [&World](const NetConnection& t_Connection)
    {
        for (uint32 Count = 0; Count < 5000 && t_Connection.Status() == Status::Resolving; ++Count)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            World.Run(10);
        }
    };

    const auto Good = Client.Driver->Connect("game.test", NetWorld::ServerPort);
    CHECK(Good->Status() == Status::Resolving);
    WaitWhileResolving(*Good);
    World.Run(400);
    CHECK(Good->Status() == Status::Connected);
    CHECK(Client.StatusList() == std::vector{Status::Resolving, Status::Connecting, Status::Connected});
    CHECK(Good->Remote() == World.ServerEndpoint());

    const auto Bad = Client.Driver->Connect("other.test", NetWorld::ServerPort);
    WaitWhileResolving(*Bad);
    CHECK(Bad->DisconnectReason() == Reason::HostNotFound);

    const auto Stopped = Client.Driver->Connect("game.test", NetWorld::ServerPort);
    Stopped->Disconnect();
    World.Run(20);
    CHECK(Stopped->DisconnectReason() == Reason::LocalRequest);
    CHECK(Good->Status() == Status::Connected);
}

TEST_CASE("Silence makes a connection unstable, and then ends it", "[NetCore][NetDriver]")
{
    NetWorld World;
    NetDriverDesc Desc;
    SECTION("with the usual times")
    {
    }
    SECTION("with --net-timeout 0")
    {
        CommandLine Line;
        const char* Args[] = {"Test", "--net-timeout", "0"};
        REQUIRE(Line.Init(3, Args));
        String Error;
        REQUIRE(Desc.Settings.ReadCommandLine(Line, Error));
        CHECK(Desc.Settings.TimeoutMs == 0);
        CHECK(Desc.Settings.ConnectTimeoutMs == 0);
    }
    Node& Server = World.AddServer(Desc);
    Node& Client = World.Add(Desc);
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(500);
    REQUIRE(Connection->Status() == Status::Connected);
    bool IsCut = true;
    Client.Cable->OnReceive = [&IsCut](std::span<const uint8>)
    {
        return !IsCut;
    };

    World.Run(900);
    CHECK(Connection->Status() == Status::Connected);
    World.Run(200);
    CHECK(Connection->Status() == Status::Unstable);
    CHECK(Connection->IsOpen());
    IsCut = false;
    World.Run(150);
    CHECK(Connection->Status() == Status::Connected);

    IsCut = true;
    World.Run(9800);
    CHECK(Connection->Status() == Status::Unstable);
    World.Run(400);
    if (Desc.Settings.TimeoutMs != 0)
    {
        CHECK(Connection->DisconnectReason() == Reason::TimedOut);
        // The way to the server is open, so it hears why
        CHECK(Server.LastReason() == Reason::TimedOut);
        return;
    }
    CHECK(Connection->Status() == Status::Unstable);
    // Longer than the send window can hold
    World.Run(250'000);
    IsCut = false;
    World.Run(500);
    CHECK(Connection->Status() == Status::Connected);
    CHECK(Server.StatusList() == std::vector{Status::Connected});
}

TEST_CASE("An idle connection has a heartbeat", "[NetCore][NetDriver]")
{
    NetWorld World;
    Node& Server = World.AddServer({});
    Node& Client = World.Add({});
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(200);
    REQUIRE(Connection->Status() == Status::Connected);

    int64 LastMs = World.NowMs();
    int64 LongestMs = 0;
    uint32 Count = 0;
    Client.Cable->OnSend = [&](const std::span<const uint8> t_Bytes)
    {
        CHECK(IsType(t_Bytes, NetPacketType::Heartbeat));
        CHECK(t_Bytes.size() == PacketHeaderBytes + 1);
        LongestMs = Math::Max(LongestMs, World.NowMs() - LastMs);
        LastMs = World.NowMs();
        ++Count;
        return true;
    };
    World.Run(1000);
    // No ack of an ack: the rate stays the same
    CHECK(Count >= 9);
    CHECK(Count <= 10);
    CHECK(LongestMs <= 101);

    // The net thread goes on when the game hangs, and says so
    const auto OnServer = Server.Driver->Connections().front();
    CHECK(OnServer->IsRemoteGameAlive());
    Client.IsGameRunning = false;
    World.Run(1800);
    CHECK(OnServer->IsRemoteGameAlive());
    World.Run(20'000);
    CHECK(OnServer->Status() == Status::Connected);
    CHECK_FALSE(OnServer->IsRemoteGameAlive());
    Client.IsGameRunning = true;
    World.Run(200);
    CHECK(OnServer->IsRemoteGameAlive());
    CHECK(Connection->Status() == Status::Connected);
}

TEST_CASE("The ping is the round trip, without the wait for the next packet", "[NetCore][NetDriver]")
{
    NetWorld World;
    World.PumpNs = NsPerMs / 4;
    const auto FromServer = SilentRecord();
    const auto FromClient = std::make_shared<Record>();
    FromClient->IsSilent = GENERATE(true, false);
    Node& Server = World.AddServer(RecorderDesc(FromServer));
    NetSimSettings Sim;
    Sim.LagMs = 80;
    Node& Client = World.Add(RecorderDesc(FromClient), {}, &Sim);
    Server.StepNs = 33 * NsPerMs;
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(5000);
    REQUIRE(Connection->Status() == Status::Connected);
    CHECK(Connection->Stats().PingMs == Catch::Approx(80.0f).margin(1.0));
    CHECK(Connection->Stats().LowestPingMs == Catch::Approx(80.0f).margin(1.0));
    CHECK(Connection->Stats().JitterMs < 1.0f);
    CHECK(Connection->Stats().LossPercent == 0.0f);
    const auto OnServer = Server.Driver->Connections().front();
    CHECK(OnServer->Stats().PingMs == Catch::Approx(80.0f).margin(1.0));
    CHECK(OnServer->Stats().ReceivedPacketsPerSecond == Catch::Approx(FromClient->IsSilent ? 10 : 100).margin(3));
    CHECK(Connection->Stats().SentPacketsPerSecond == Catch::Approx(FromClient->IsSilent ? 10 : 100).margin(3));
    CHECK(Connection->Stats().SentBytesPerSecond > 0);
}

TEST_CASE("The handshake makes one connection, whatever is lost or repeated", "[NetCore][NetDriver]")
{
    NetWorld World;
    Node& Server = World.AddServer({});
    Node& Client = World.Add({});

    SECTION("the first two Accepted are lost")
    {
        uint32 Count = 0;
        Server.Cable->OnSend = [&Count](const std::span<const uint8> t_Bytes)
        {
            return !IsType(t_Bytes, NetPacketType::Accepted) || ++Count > 2;
        };
        const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
        World.Run(700);
        CHECK(Count == 3);
        CHECK(Connection->Status() == Status::Connected);
        CHECK(Server.StatusList() == std::vector{Status::Connected});
        World.Run(2000);
        CHECK(Connection->Status() == Status::Connected);
    }

    SECTION("each packet of the handshake comes again later, also after the end")
    {
        std::vector<std::vector<uint8>> Old;
        Client.Cable->OnSend = [&Old](const std::span<const uint8> t_Bytes)
        {
            Old.emplace_back(t_Bytes.begin(), t_Bytes.end());
            return true;
        };
        const NetEndpoint Local = Client.Driver->LocalEndpoint();
        const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
        World.Run(300);
        REQUIRE(Connection->Status() == Status::Connected);
        Client.Cable->OnSend = {};
        Client.Driver.reset();
        World.Run(100);
        REQUIRE(Server.Driver->Connections().empty());
        const auto Same = World.Open(Local);
        REQUIRE(Same != nullptr);
        for (std::vector<uint8>& Bytes : Old)
        {
            const Datagram Item{World.ServerEndpoint(), Bytes};
            SocketResult Result = SocketResult::Ok;
            Same->Send({&Item, 1}, Result);
        }
        World.Run(100);
        CHECK(Server.Driver->Connections().empty());
        // The cookie is too old now
        World.Run(12'000);
        for (std::vector<uint8>& Bytes : Old)
        {
            const Datagram Item{World.ServerEndpoint(), Bytes};
            SocketResult Result = SocketResult::Ok;
            Same->Send({&Item, 1}, Result);
        }
        World.Run(100);
        CHECK(Server.Driver->Connections().empty());
        CHECK(Server.StatusList() == std::vector{Status::Connected, Status::Disconnected});
    }

    SECTION("a bad network")
    {
        NetSimSettings Sim;
        Sim.LagMs = 60;
        Sim.JitterMs = 20;
        Sim.LossPercent = 30;
        Sim.DuplicatePercent = 30;
        Sim.ReorderPercent = 30;
        uint32 Connected = 0;
        for (uint64 Seed = 1; Seed <= 20; ++Seed)
        {
            Sim.Seed = Seed;
            Node& Bad = World.Add({}, {}, &Sim);
            const auto Connection = Bad.Driver->Connect(World.ServerEndpoint());
            World.Run(5100);
            Connected += Connection->IsOpen() ? 1 : 0;
            Connection->Disconnect();
            World.Run(1000);
        }
        CHECK(Connected >= 19);
        std::set<const NetConnection*> Made;
        for (const NetEvent& Event : Server.Events)
        {
            Made.insert(Event.Connection.get());
        }
        CHECK(Made.size() >= Connected);
        CHECK(Made.size() <= 20);
    }
}

TEST_CASE("False requests make no connection and get small answers", "[NetCore][NetDriver]")
{
    NetWorld World;
    Node& Server = World.AddServer({});
    uint32 Answers = 0;
    std::size_t Largest = 0;
    Server.Cable->OnSend = [&](const std::span<const uint8> t_Bytes)
    {
        ++Answers;
        Largest = Math::Max(Largest, t_Bytes.size());
        return true;
    };

    // A real request, and the answer to a challenge
    std::vector<uint8> Request;
    std::vector<uint8> Response;
    NetEndpoint RealEndpoint;
    {
        Node& Client = World.Add({});
        RealEndpoint = Client.Driver->LocalEndpoint();
        Client.Cable->OnSend = [&](const std::span<const uint8> t_Bytes)
        {
            (IsType(t_Bytes, NetPacketType::ConnectRequest) ? Request : Response)
                .assign(t_Bytes.begin(), t_Bytes.end());
            return IsType(t_Bytes, NetPacketType::ConnectRequest);
        };
        const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
        World.Run(50);
        Connection->Disconnect();
        World.Run(50);
    }
    REQUIRE(Request.size() == MaxPacketBytes);
    REQUIRE(Response.size() == MaxPacketBytes);
    Answers = 0;

    SimRandom Random(3, SimRandom::StreamOf("NetDriverTests.Flood"));
    for (uint32 Index = 0; Index < 5000; ++Index)
    {
        // Once the right address with another port, else another address with the right port
        NetEndpoint FromEndpoint = RealEndpoint;
        if (Index == 1)
        {
            --FromEndpoint.Port;
        }
        else
        {
            FromEndpoint.Address = IpAddress::FromV4(20, static_cast<uint8>(Index >> 8), static_cast<uint8>(Index), 1);
        }
        const auto From = World.Open(FromEndpoint);
        REQUIRE(From != nullptr);
        std::vector<uint8> Guess = Response;
        // The cookie of another address, or a random one
        for (uint32 Byte = 13; Index % 2 == 0 && Byte < 21; ++Byte)
        {
            Guess[Byte] = static_cast<uint8>(Random.NextU64());
        }
        for (std::vector<uint8>* Bytes : {&Request, &Guess})
        {
            const Datagram Item{World.ServerEndpoint(), *Bytes};
            SocketResult Result = SocketResult::Ok;
            From->Send({&Item, 1}, Result);
        }
        if (Index % 50 == 0)
        {
            World.Run(1);
        }
    }
    World.Run(50);
    CHECK(Answers == 5000);
    CHECK(Largest < 30);
    CHECK(Server.Events.empty());
    CHECK(Server.Driver->Connections().empty());

    // A short request gets no answer, because that could be larger
    Answers = 0;
    Request.pop_back();
    const auto From = World.Open({IpAddress::FromV4(30, 0, 0, 1), 99});
    const Datagram Item{World.ServerEndpoint(), Request};
    SocketResult Result = SocketResult::Ok;
    From->Send({&Item, 1}, Result);
    World.Run(10);
    CHECK(Answers == 0);
}

TEST_CASE("False requests do not lock out the players of a network", "[NetCore][NetDriver]")
{
    NetWorld World;
    World.AddServer({});
    Node& Client = World.Add({}, {IpAddress::FromV4(50, 1, 1, 77), 5000});
    std::vector<uint8> Request;
    Client.Cable->OnSend = [&Request](const std::span<const uint8> t_Bytes)
    {
        Request.assign(t_Bytes.begin(), t_Bytes.end());
        return false;
    };
    const auto First = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(20);
    First->Disconnect();
    Client.Cable->OnSend = {};
    const auto Liar = World.Open({IpAddress::FromV4(50, 1, 1, 1), 1});
    std::shared_ptr<NetConnection> Connection;
    for (uint32 Count = 0; Count < 3000; ++Count)
    {
        if (Count == 2000)
        {
            Connection = Client.Driver->Connect(World.ServerEndpoint());
        }
        const Datagram Item{World.ServerEndpoint(), Request};
        SocketResult Result = SocketResult::Ok;
        Liar->Send({&Item, 1}, Result);
        World.Run(1);
    }
    CHECK(Connection->Status() == Status::Connected);
}

TEST_CASE("New connections from one network are limited", "[NetCore][NetDriver]")
{
    NetWorld World;
    NetDriverDesc Desc;
    SECTION("in their rate, and all get in at the end")
    {
        Desc.MaxConnections = 100;
        Desc.MaxConnectionsPerAddress = 100;
        Node& Server = World.AddServer(Desc);
        for (uint8 Index = 1; Index <= 60; ++Index)
        {
            World.Add({}, {IpAddress::FromV4(40, 0, 0, Index), 5000}).Driver->Connect(World.ServerEndpoint());
        }
        World.Run(100);
        CHECK(Server.Driver->Connections().size() >= 40);
        CHECK(Server.Driver->Connections().size() <= 43);
        World.Run(2500);
        CHECK(Server.Driver->Connections().size() == 60);
    }
    SECTION("and one site with IPv6 counts as one address")
    {
        Desc.MaxConnectionsPerAddress = 2;
        Node& Server = World.AddServer(Desc);
        std::vector<std::shared_ptr<NetConnection>> All;
        for (const char* Address :
             {"2001:db8:0:1100::1", "2001:db8:0:1100::2", "2001:db8:0:11ff::3", "2001:db8:0:1200::1"})
        {
            Node& Client = World.Add({}, {*IpAddress::Parse(Address), 5000});
            All.push_back(Client.Driver->Connect(World.ServerEndpoint()));
            World.Run(50);
        }
        CHECK(All[1]->Status() == Status::Connected);
        CHECK(All[2]->DisconnectReason() == Reason::ServerFull);
        CHECK(All[3]->Status() == Status::Connected);
        CHECK(Server.Driver->Connections().size() == 3);
    }
}

TEST_CASE("A client that gives up during the handshake leaves nobody on the server", "[NetCore][NetDriver]")
{
    NetWorld World;
    Node& Server = World.AddServer({});
    NetSimSettings Sim;
    Sim.LagMs = 100;
    Node& Client = World.Add({}, {}, &Sim);
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    for (uint32 Count = 0; Count < 1000 && Server.Events.empty(); ++Count)
    {
        World.Run(1);
    }
    REQUIRE(Server.StatusList() == std::vector{Status::Connected});
    REQUIRE(Connection->Status() == Status::Connecting);
    Connection->Disconnect();
    SECTION("when the Accepted arrives late")
    {
    }
    SECTION("when the Accepted is lost")
    {
        Client.Cable->OnReceive = [](const std::span<const uint8> t_Bytes)
        {
            return !IsType(t_Bytes, NetPacketType::Accepted);
        };
    }
    SECTION("and it can ask again at once")
    {
        uint32 Count = 0;
        Client.Cable->OnReceive = [&Count](const std::span<const uint8> t_Bytes)
        {
            return !IsType(t_Bytes, NetPacketType::Accepted) || ++Count > 2;
        };
        const auto Second = Client.Driver->Connect(World.ServerEndpoint());
        World.Run(3000);
        CHECK(Second->Status() == Status::Connected);
        CHECK(Server.Driver->Connections().size() == 1);
        CHECK(Server.StatusList() == std::vector{Status::Connected, Status::Disconnected, Status::Connected});
        return;
    }
    World.Run(400);
    CHECK(Connection->DisconnectReason() == Reason::LocalRequest);
    CHECK(Server.LastReason() == Reason::RemoteRequest);
    CHECK(Server.Driver->Connections().empty());
}

TEST_CASE("A client that gave up can connect when the server never heard of the first try", "[NetCore][NetDriver]")
{
    NetWorld World;
    Node& Server = World.AddServer({});
    Node& Client = World.Add({});
    bool IsLost = true;
    uint32 Lost = 0;
    Client.Cable->OnSend = [&](std::vector<uint8>& t_Bytes)
    {
        const bool IsDropped = IsLost && IsType(t_Bytes, NetPacketType::ChallengeResponse);
        Lost += IsDropped ? 1 : 0;
        return !IsDropped;
    };
    // The heartbeats of the new connection come before its Accepted
    uint32 Accepted = 0;
    uint32 Heartbeats = 0;
    Client.Cable->OnReceive = [&](const std::span<const uint8> t_Bytes)
    {
        Heartbeats += IsType(t_Bytes, NetPacketType::Heartbeat) && Accepted <= 2 ? 1 : 0;
        return !IsType(t_Bytes, NetPacketType::Accepted) || ++Accepted > 2;
    };
    const auto First = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(100);
    REQUIRE(Lost > 0);
    First->Disconnect();
    World.Run(10);
    REQUIRE(Server.Events.empty());
    IsLost = false;

    const auto Second = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(3000);
    CHECK(Heartbeats > 0);
    CHECK(Second->Status() == Status::Connected);
    CHECK(Server.StatusList() == std::vector{Status::Connected});
}

TEST_CASE("A client keeps its connection when its address changes", "[NetCore][NetDriver]")
{
    NetWorld World;
    const auto FromServer = std::make_shared<Record>();
    const auto FromClient = std::make_shared<Record>();
    Node& Server = World.AddServer(RecorderDesc(FromServer));
    Node& Client = World.Add(RecorderDesc(FromClient));
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(500);
    const auto OnServer = Server.Driver->Connections().front();

    const NetEndpoint NewEndpoint{IpAddress::FromV4(10, 0, 0, 7), 4000};
    Client.Cable->NewPath = World.Open(NewEndpoint);
    World.Run(500);
    CHECK(OnServer->Remote() == NewEndpoint);
    CHECK(Connection->Status() == Status::Connected);
    CHECK(Client.StatusList() == std::vector{Status::Connecting, Status::Connected});
    CHECK(Server.StatusList() == std::vector{Status::Connected});
    const std::size_t Before = FromServer->Read.size();
    World.Run(500);
    CHECK(FromServer->Read.size() > Before + 30);

    // Somebody else who copies a packet, but does not see what is sent to him, moves nothing
    std::vector<uint8> Stolen;
    Client.Cable->OnSend = [&Stolen](const std::span<const uint8> t_Bytes)
    {
        Stolen.assign(t_Bytes.begin(), t_Bytes.end());
        return false;
    };
    World.Run(20);
    Client.Cable->OnSend = {};
    const auto Thief = World.Open({IpAddress::FromV4(66, 0, 0, 1), 1});
    const Datagram Item{World.ServerEndpoint(), Stolen};
    SocketResult Result = SocketResult::Ok;
    Thief->Send({&Item, 1}, Result);
    World.Run(300);
    CHECK(OnServer->Remote() == NewEndpoint);
    CHECK(OnServer->Status() == Status::Connected);
}

TEST_CASE("A bad packet ends the connection", "[NetCore][NetDriver]")
{
    NetWorld World;
    const auto FromServer = std::make_shared<Record>();
    const auto FromClient = std::make_shared<Record>();
    Node& Server = World.AddServer(RecorderDesc(FromServer));
    Node& Client = World.Add(RecorderDesc(FromClient));
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(200);
    REQUIRE(Connection->Status() == Status::Connected);

    std::function<void(std::vector<uint8>&)> Change = [](std::vector<uint8>&) {
    };
    SECTION("a stream refuses it")
    {
        FromServer->RefusesAll = true;
    }
    SECTION("the ack of a packet that was never sent")
    {
        Change = [](std::vector<uint8>& t_Bytes)
        {
            // The top byte of the ack
            t_Bytes[16] = static_cast<uint8>(t_Bytes[16] + 0x40);
        };
    }
    SECTION("a stream that does not exist")
    {
        Change = [](std::vector<uint8>& t_Bytes)
        {
            t_Bytes[PacketHeaderBytes] = 1;
        };
    }
    SECTION("a section that is longer than the packet")
    {
        Change = [](std::vector<uint8>& t_Bytes)
        {
            t_Bytes[PacketHeaderBytes + 2] |= 0x3F;
        };
    }
    SECTION("the same stream twice")
    {
        Change = [](std::vector<uint8>& t_Bytes)
        {
            std::vector<uint8> Result(MaxPacketBytes);
            BitReader In(std::span<const uint8>(t_Bytes).subspan(PacketHeaderBytes));
            const uint64 Section = In.Bits(62);
            BitWriter Out(Result);
            Out.Bytes(std::span(t_Bytes).first(PacketHeaderBytes));
            Out.Bits(Section, 62);
            Out.Bits(Section, 62);
            Result.resize(Out.Written().size());
            t_Bytes = Result;
        };
    }
    SECTION("more data than any correct build sends")
    {
        Change = [](std::vector<uint8>& t_Bytes)
        {
            t_Bytes.resize(MaxPacketBytes);
        };
    }
    bool IsDone = false;
    Client.Cable->OnSend = [&](std::vector<uint8>& t_Bytes)
    {
        if (!IsDone && IsType(t_Bytes, NetPacketType::Payload))
        {
            IsDone = true;
            Change(t_Bytes);
        }
        return true;
    };
    World.Run(100);
    CHECK(Server.LastReason() == Reason::BadData);
    CHECK(Connection->DisconnectReason() == Reason::BadData);
    CHECK(Server.Driver->Connections().empty());
}

TEST_CASE("Each packet gets exactly one report", "[NetCore][NetDriver]")
{
    NetWorld World;
    const auto FromServer = std::make_shared<Record>();
    const auto FromClient = std::make_shared<Record>();
    NetDriverDesc ServerDesc = RecorderDesc(FromServer);
    NetDriverDesc ClientDesc = RecorderDesc(FromClient);
    NetSimSettings Sim;
    int64 Ms = 20'000;
    SECTION("on a bad network")
    {
        Sim.LagMs = 100;
        Sim.JitterMs = 20;
        Sim.LossPercent = 30;
        Sim.DuplicatePercent = 10;
        Sim.ReorderPercent = 10;
    }
    SECTION("over the end of the 16 bits of a sequence")
    {
        Sim.LagMs = 20;
        Sim.LossPercent = 2;
        for (NetDriverDesc* Desc : {&ServerDesc, &ClientDesc})
        {
            Desc->Settings.StartBytesPerSecond = 1024 * 1024;
            Desc->Settings.MinBytesPerSecond = 1024 * 1024;
            Desc->Settings.MaxBytesPerSecond = 1024 * 1024;
        }
        Ms = 80'000;
        FromServer->PacketsPerSend = 10;
        FromClient->PacketsPerSend = 10;
    }
    Node& Server = World.AddServer(ServerDesc);
    Node& Client = World.Add(ClientDesc, {}, &Sim);
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(Ms);
    REQUIRE(Connection->IsOpen());
    CheckReports(*FromServer, *FromClient, false);
    CheckReports(*FromClient, *FromServer, false);
    CHECK(FromClient->Delivered.size() > FromClient->Written.size() / 2);
    CHECK_FALSE(FromClient->Lost.empty());
    if (Sim.LossPercent < 10)
    {
        CHECK(FromClient->Written.size() > 70'000);
    }

    // The ones on their way are lost when it ends, on both sides
    if (Ms > 50'000)
    {
        Connection->Disconnect();
        World.Run(300);
    }
    else
    {
        Client.Driver.reset();
        Server.Driver.reset();
    }
    CHECK(Connection->Status() == Status::Disconnected);
    CheckReports(*FromServer, *FromClient, true);
    CheckReports(*FromClient, *FromServer, true);
}

TEST_CASE("Messages and payloads on a bad network", "[NetCore][NetDriver]")
{
    NetWorld World;
    const auto MakeDesc = []()
    {
        NetDriverDesc Desc;
        Desc.Streams.push_back(MessageStream::Describe(
            "Messages",
            {NetChannelMode::ReliableOrdered, NetChannelMode::ReliableUnordered, NetChannelMode::Unreliable}));
        Desc.Streams.push_back(BulkStream::Describe("Bulk", BulkDirection::ToServer));
        return Desc;
    };
    NetSimSettings Sim;
    Sim.LagMs = 80;
    Sim.JitterMs = 20;
    Sim.LossPercent = 30;
    Sim.DuplicatePercent = 10;
    Sim.ReorderPercent = 10;
    Sim.Seed = GENERATE(1, 2, 3);
    Node& Server = World.AddServer(MakeDesc());
    Node& Client = World.Add(MakeDesc(), {}, &Sim);
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    auto& ToServer = static_cast<MessageStream&>(Connection->Stream(0));

    std::vector<uint8> Payload(200'000);
    std::iota(Payload.begin(), Payload.end(), uint8{0});
    REQUIRE(static_cast<BulkStream&>(Connection->Stream(1)).Send(Payload));

    constexpr uint32 MessageCount = 600;
    std::array<uint32, 3> Next{};
    int64 NextUnreliableMs = 0;
    Client.OnStep = [&]()
    {
        for (uint32 Channel = 0; Channel < 3; ++Channel)
        {
            const uint32 Number = Next[Channel];
            // Some are split, and one of them is as long as it can be
            const std::size_t Size = Number == 100      ? MessageStream::MaxMessageBytes
                                     : Number % 50 == 0 ? 700
                                                        : Number % 40;
            // The unreliable ones come at a rate that the budget can carry. Older ones would be dropped
            if (Channel == 2 && World.NowMs() < NextUnreliableMs)
            {
                continue;
            }
            NextUnreliableMs = Channel == 2 ? World.NowMs() + 100 : NextUnreliableMs;
            if (Number < MessageCount && ToServer.Send(Channel, NumberMessage(Number, Size)))
            {
                ++Next[Channel];
            }
        }
    };
    std::array<std::vector<uint32>, 3> Arrived;
    std::vector<uint8> ArrivedPayload;
    uint32 WrongBytes = 0;
    Server.OnStep = [&]()
    {
        for (const auto& Item : Server.Driver->Connections())
        {
            NetMessage Message;
            while (static_cast<MessageStream&>(Item->Stream(0)).Poll(Message))
            {
                const uint32 Number = NumberOf(Message);
                WrongBytes += Message.Bytes == NumberMessage(Number, Message.Bytes.size()) ? 0 : 1;
                Arrived[Message.Channel].push_back(Number);
            }
            static_cast<BulkStream&>(Item->Stream(1)).Poll(ArrivedPayload);
        }
    };
    World.Run(90'000);

    REQUIRE(Connection->IsOpen());
    CHECK(WrongBytes == 0);
    std::vector<uint32> All(MessageCount);
    std::iota(All.begin(), All.end(), 0);
    CHECK(Arrived[0] == All);
    CHECK(Arrived[1] != All);
    std::ranges::sort(Arrived[1]);
    CHECK(Arrived[1] == All);
    // Once each, always newer, and not all
    CHECK(std::ranges::adjacent_find(Arrived[2], std::greater_equal<>()) == Arrived[2].end());
    CHECK(Arrived[2].size() > MessageCount / 4);
    CHECK(Arrived[2].size() < MessageCount);
    CHECK(ArrivedPayload == Payload);
    CHECK(ToServer.WaitingCount(0) == 0);
    CHECK(static_cast<BulkStream&>(Connection->Stream(1)).WaitingCount() == 0);
    CHECK(Connection->StreamStats(1).SentBits > Payload.size() * 8);
    CHECK(Connection->Stats().BudgetBytesPerSecond == NetSettings().MinBytesPerSecond);
}

TEST_CASE("Nothing that was acked is missing when the game hangs", "[NetCore][NetDriver]")
{
    NetWorld World;
    const auto FromServer = SilentRecord();
    const auto FromClient = std::make_shared<Record>();
    const auto MakeDesc = [](const std::shared_ptr<Record>& t_Record)
    {
        NetDriverDesc Desc = RecorderDesc(t_Record);
        Desc.Streams.push_back(MessageStream::Describe("Messages", {NetChannelMode::ReliableOrdered}));
        return Desc;
    };
    Node& Server = World.AddServer(MakeDesc(FromServer));
    Node& Client = World.Add(MakeDesc(FromClient));
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    uint32 Next = 0;
    Client.OnStep = [&]()
    {
        Next += static_cast<MessageStream&>(Connection->Stream(1)).Send(0, NumberMessage(Next, 4)) ? 1 : 0;
    };
    std::vector<uint32> Arrived;
    Server.OnStep = [&]()
    {
        for (const auto& Item : Server.Driver->Connections())
        {
            NetMessage Message;
            while (static_cast<MessageStream&>(Item->Stream(1)).Poll(Message))
            {
                Arrived.push_back(NumberOf(Message));
            }
        }
    };
    World.Run(200);
    REQUIRE(Connection->IsOpen());

    // 100 packets per second, and there is a place for 256
    Server.IsGameRunning = false;
    World.Run(8000);
    CHECK(Connection->Status() == Status::Connected);
    CHECK(FromClient->Lost.size() > 200);
    const std::size_t Acked = FromClient->Delivered.size();
    CHECK(Acked >= 256);
    Server.IsGameRunning = true;
    World.Run(3000);
    Client.OnStep = {};
    World.Run(1000);
    CheckReports(*FromClient, *FromServer, false);
    std::vector<uint32> All(Next);
    std::iota(All.begin(), All.end(), 0);
    CHECK(Arrived == All);
    CHECK(FromClient->Delivered.size() > Acked + 200);
}

TEST_CASE("A burst on a good network loses nothing", "[NetCore][NetDriver]")
{
    NetWorld World;
    const auto FromServer = SilentRecord();
    const auto FromClient = SilentRecord();
    const auto MakeDesc = [](const std::shared_ptr<Record>& t_Record)
    {
        NetDriverDesc Desc = RecorderDesc(t_Record);
        Desc.Settings.MaxBytesPerSecond = 4 * 1024 * 1024;
        Desc.Settings.StartBytesPerSecond = Desc.Settings.MaxBytesPerSecond;
        return Desc;
    };
    World.AddServer(MakeDesc(FromServer));
    Node& Client = World.Add(MakeDesc(FromClient));
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(200);
    REQUIRE(Connection->IsOpen());
    FromClient->Padding = 1000;
    FromClient->PacketsPerSend = 200;
    FromClient->IsSilent = false;
    Client.OnStep = [&]()
    {
        FromClient->IsSilent = FromClient->Written.size() >= 200;
    };
    World.Run(500);
    CHECK(FromClient->Written.size() == 200);
    CHECK(FromClient->Delivered.size() == 200);
    CHECK(FromClient->Lost.empty());
    CHECK(FromServer->Read.size() == 200);
}

TEST_CASE("The send budget holds back what can wait", "[NetCore][NetDriver]")
{
    NetWorld World;
    const auto MakeRecords = []()
    {
        return std::vector{std::make_shared<Record>(), std::make_shared<Record>()};
    };
    const auto FromClient = MakeRecords();
    const auto FromServer = std::vector{SilentRecord(), SilentRecord()};
    const auto MakeDesc = [](const std::vector<std::shared_ptr<Record>>& t_Records)
    {
        NetDriverDesc Desc;
        Desc.Streams.push_back(RecorderStream::Describe(t_Records[0], NetStreamBudget::Always));
        Desc.Streams.push_back(RecorderStream::Describe(t_Records[1]));
        Desc.Streams.push_back(BulkStream::Describe("Bulk", BulkDirection::ToServer));
        Desc.Settings.MinBytesPerSecond = 32 * 1024;
        Desc.Settings.MaxBytesPerSecond = 32 * 1024;
        return Desc;
    };
    Node& Server = World.AddServer(MakeDesc(FromServer));
    Node& Client = World.Add(MakeDesc(FromClient));
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    FromClient[0]->Padding = 20;

    SECTION("a payload leaves the rest alone")
    {
        FromClient[1]->Padding = 100;
        REQUIRE(static_cast<BulkStream&>(Connection->Stream(2)).Send(std::vector<uint8>(4'000'000, 7)));
        World.Run(2000);
        const std::size_t Steps = FromClient[1]->Written.size();
        World.Run(10'000);
        // 100 sim frames per second, and none without this stream
        CHECK(FromClient[1]->Written.size() - Steps >= 995);
        CHECK(Connection->Stats().SentBytesPerSecond > 29'000);
        CHECK(Connection->Stats().SentBytesPerSecond < 35'000);
        auto& Bulk = static_cast<BulkStream&>(Server.Driver->Connections().front()->Stream(2));
        CHECK(Bulk.ReceivedBytes() > 100'000);
        CHECK(Bulk.ExpectedBytes() == 4'000'000);
    }

    SECTION("when nothing comes through, only the first stream goes on")
    {
        World.Run(500);
        REQUIRE(Connection->IsOpen());
        bool IsCut = true;
        Client.Cable->OnSend = [&IsCut](std::span<const uint8>)
        {
            return !IsCut;
        };
        World.Run(1200);
        const std::size_t Always = FromClient[0]->Written.size();
        const std::size_t Normal = FromClient[1]->Written.size();
        World.Run(1000);
        CHECK(FromClient[0]->Written.size() >= Always + 99);
        CHECK(FromClient[1]->Written.size() == Normal);
        IsCut = false;
        World.Run(500);
        CHECK(FromClient[1]->Written.size() > Normal + 30);
    }

    SECTION("a stream that writes too much loses only its own part")
    {
        World.Run(200);
        FromClient[0]->WritesTooMuch = true;
        World.Run(200);
        FromClient[0]->WritesTooMuch = false;
        World.Run(200);
        CHECK(Connection->IsOpen());
        CHECK(FromClient[0]->Lost.size() >= 19);
        CHECK(FromClient[1]->Lost.empty());
        Client.Driver.reset();
        CheckReports(*FromClient[0], *FromServer[0], true);
        CheckReports(*FromClient[1], *FromServer[1], true);
    }
}

TEST_CASE("A large unreliable message does not stop a reliable channel", "[NetCore][NetDriver]")
{
    NetWorld World;
    NetDriverDesc Desc;
    Desc.Streams.push_back(
        MessageStream::Describe("Messages", {NetChannelMode::Unreliable, NetChannelMode::ReliableOrdered}));
    // The message needs two seconds, which is much more than the time after which a reliable one goes again
    Desc.Settings.StartBytesPerSecond = Desc.Settings.MinBytesPerSecond;
    Desc.Settings.MaxBytesPerSecond = Desc.Settings.MinBytesPerSecond;
    Node& Server = World.AddServer(Desc);
    NetSimSettings Sim;
    Sim.LagMs = 30;
    Node& Client = World.Add(Desc, {}, &Sim);
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    auto& Messages = static_cast<MessageStream&>(Connection->Stream(0));
    REQUIRE(Messages.Send(0, NumberMessage(1, MessageStream::MaxMessageBytes)));
    REQUIRE(Messages.Send(1, NumberMessage(2, 10)));
    std::vector<uint32> Arrived;
    Server.OnStep = [&]()
    {
        NetMessage Message;
        while (!Server.Driver->Connections().empty() &&
               static_cast<MessageStream&>(Server.Driver->Connections().front()->Stream(0)).Poll(Message))
        {
            Arrived.push_back(NumberOf(Message));
        }
    };
    World.Run(4000);
    CHECK(Arrived == std::vector<uint32>{1, 2});
    CHECK(Connection->StreamStats(0).SentBits < 18 * 1024 * 8);
}

TEST_CASE("Small payloads survive a game that hangs", "[NetCore][NetDriver]")
{
    NetWorld World;
    constexpr uint32 MaxBytes = 16 * 1024;
    NetDriverDesc Desc;
    Desc.Streams.push_back(BulkStream::Describe("Bulk", BulkDirection::ToServer, MaxBytes));
    Desc.Settings.StartBytesPerSecond = Desc.Settings.MaxBytesPerSecond;
    Node& Server = World.AddServer(Desc);
    Node& Client = World.Add(Desc);
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    uint32 Sent = 0;
    bool IsSending = true;
    Client.OnStep = [&]()
    {
        auto& Bulk = static_cast<BulkStream&>(Connection->Stream(0));
        while (IsSending && Bulk.WaitingCount() < 4)
        {
            Sent += Bulk.Send(std::vector<uint8>(MaxBytes, static_cast<uint8>(Sent))) ? 1 : 0;
        }
    };
    uint32 Arrived = 0;
    uint32 Largest = 0;
    Server.OnStep = [&]()
    {
        std::vector<uint8> Payload;
        uint32 Count = 0;
        while (!Server.Driver->Connections().empty() &&
               static_cast<BulkStream&>(Server.Driver->Connections().front()->Stream(0)).Poll(Payload))
        {
            CHECK(Payload == std::vector<uint8>(MaxBytes, static_cast<uint8>(Arrived)));
            ++Arrived;
            ++Count;
        }
        Largest = Math::Max(Largest, Count);
    };
    World.Run(500);
    REQUIRE(Connection->IsOpen());
    Server.IsGameRunning = false;
    World.Run(9000);
    Server.IsGameRunning = true;
    World.Run(2000);
    IsSending = false;
    // The hang looked like loss, so the send rate is low for a while
    for (uint32 Second = 0; Second < 20 && Arrived != Sent; ++Second)
    {
        World.Run(1000);
    }
    CHECK(Connection->Status() == Status::Connected);
    // The 256 packets that can wait were there, many times the largest payload
    CHECK(Largest * MaxBytes > 200 * 1024);
    CHECK(Arrived == Sent);
}

TEST_CASE("After a bad network the other streams go on soon", "[NetCore][NetDriver]")
{
    NetWorld World;
    const auto Commands = std::make_shared<Record>();
    Commands->Padding = 300;
    const auto MakeDesc = [](const std::shared_ptr<Record>& t_Record)
    {
        NetDriverDesc Desc;
        Desc.Streams.push_back(RecorderStream::Describe(t_Record, NetStreamBudget::Always));
        Desc.Streams.push_back(MessageStream::Describe("Messages", {NetChannelMode::ReliableOrdered}));
        return Desc;
    };
    Node& Server = World.AddServer(MakeDesc(SilentRecord()));
    Node& Client = World.Add(MakeDesc(Commands));
    Client.StepNs = 16 * NsPerMs;
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    SimRandom Random(4, SimRandom::StreamOf("NetDriverTests.Debt"));
    bool IsBad = true;
    Client.Cable->OnSend = [&](std::span<const uint8>)
    {
        return !IsBad || Random.RangeInclusive(1, 4) != 1;
    };
    uint32 Next = 0;
    Client.OnStep = [&]()
    {
        while (static_cast<MessageStream&>(Connection->Stream(1)).Send(0, NumberMessage(Next, 100)))
        {
            ++Next;
        }
    };
    uint32 Arrived = 0;
    Server.OnStep = [&]()
    {
        NetMessage Message;
        while (!Server.Driver->Connections().empty() &&
               static_cast<MessageStream&>(Server.Driver->Connections().front()->Stream(1)).Poll(Message))
        {
            ++Arrived;
        }
    };
    World.Run(30'000);
    REQUIRE(Connection->IsOpen());
    CHECK(Connection->Stats().BudgetBytesPerSecond < 12 * 1024);
    IsBad = false;
    const uint32 Before = Arrived;
    World.Run(4000);
    CHECK(Arrived > Before + 20);
    World.Run(30'000);
    CHECK(Connection->Status() == Status::Connected);
}

TEST_CASE("A reliable channel that stays full ends the connection", "[NetCore][NetDriver]")
{
    NetWorld World;
    NetDriverDesc Desc;
    Desc.Streams.push_back(MessageStream::Describe("Messages", {NetChannelMode::ReliableOrdered}));
    Node& Server = World.AddServer(Desc);
    Node& Client = World.Add(Desc);
    const auto Connection = Client.Driver->Connect(World.ServerEndpoint());
    World.Run(100);
    // It answers, but its game takes nothing
    Server.IsGameRunning = false;
    auto& Messages = static_cast<MessageStream&>(Connection->Stream(0));
    bool WasRefused = false;
    Client.OnStep = [&]()
    {
        while (!WasRefused || Messages.WaitingCount(0) < 200)
        {
            if (!Messages.Send(0, std::vector<uint8>(1000)))
            {
                WasRefused = true;
                return;
            }
        }
        WasRefused = !Messages.Send(0, std::vector<uint8>(1000)) || WasRefused;
    };
    World.Run(9000);
    CHECK(WasRefused);
    CHECK(Connection->Status() == Status::Connected);
    World.Run(12'000);
    CHECK(Connection->DisconnectReason() == Reason::TimedOut);
}

TEST_CASE("Random packets do no harm", "[NetCore][NetDriver]")
{
    NetWorld World;
    NetDriverDesc Desc;
    Desc.Streams.push_back(MessageStream::Describe(
        "Messages", {NetChannelMode::ReliableOrdered, NetChannelMode::ReliableUnordered, NetChannelMode::Unreliable}));
    Desc.Streams.push_back(BulkStream::Describe("Bulk", BulkDirection::ToServer));
    Desc.Settings.HeartbeatMs = 20;
    SimRandom Random(11, SimRandom::StreamOf("NetDriverTests.Fuzz"));
    const auto Damage = [&Random](std::vector<uint8>& t_Bytes)
    {
        if (Random.RangeInclusive(0, 9) != 0)
        {
            return true;
        }
        if (Random.RangeInclusive(0, 3) == 0)
        {
            t_Bytes.resize(static_cast<std::size_t>(Random.RangeInclusive(0, static_cast<int32>(t_Bytes.size()))));
        }
        for (int32 Count = Random.RangeInclusive(0, 4); Count > 0 && !t_Bytes.empty(); --Count)
        {
            // Mostly after the connection id, which would only make it a packet of nobody
            const int32 First = t_Bytes.size() > 9 && Random.RangeInclusive(0, 5) != 0 ? 9 : 0;
            const auto Place = static_cast<std::size_t>(
                Random.RangeInclusive(First, static_cast<int32>(Math::Min<std::size_t>(t_Bytes.size(), 60)) - 1));
            t_Bytes[Math::Min(Place, t_Bytes.size() - 1)] ^= static_cast<uint8>(1u << Random.RangeInclusive(0, 7));
        }
        return true;
    };
    Node& Server = World.AddServer(Desc);
    Node& Client = World.Add(Desc);
    Server.Cable->OnSend = Damage;
    Client.Cable->OnSend = Damage;
    std::shared_ptr<NetConnection> Connection;
    uint32 Number = 0;
    uint32 Opened = 0;
    Client.OnStep = [&]()
    {
        if (Connection == nullptr || Connection->Status() == Status::Disconnected)
        {
            Connection = Client.Driver->Connect(World.ServerEndpoint());
            (void)static_cast<BulkStream&>(Connection->Stream(1)).Send(std::vector<uint8>(20'000, 3));
            ++Opened;
        }
        for (uint32 Channel = 0; Channel < 3; ++Channel)
        {
            ++Number;
            (void)static_cast<MessageStream&>(Connection->Stream(0))
                .Send(Channel, NumberMessage(Number, Number % 97 == 0 ? 3000 : 20));
        }
    };
    World.Run(60'000);
    CHECK(Opened > 20);
    CHECK(Server.Driver->Connections().size() <= 2);
}

TEST_CASE("A driver with its own thread", "[NetCore][NetDriver]")
{
    const auto Network = std::make_shared<LoopbackNetwork>();
    const auto FromServer = std::make_shared<Record>();
    const auto FromClient = std::make_shared<Record>();
    const auto MakeDriver = [&Network](const std::shared_ptr<Record>& t_Record, const bool t_IsServer)
    {
        NetDriverDesc Desc = RecorderDesc(t_Record);
        Desc.Streams.push_back(MessageStream::Describe("Messages", {NetChannelMode::ReliableOrdered}));
        Desc.AcceptsConnections = t_IsServer;
        std::unique_ptr<NetTransport> Transport = LoopbackTransport::Open(Network);
        if (t_IsServer)
        {
            // Only here: what a SimulatedTransport holds is lost at its end, and that would be the goodbye of the
            // client
            NetSimSettings Sim;
            Sim.LagMs = 4;
            Sim.LossPercent = 10;
            Transport = std::make_unique<SimulatedTransport>(std::move(Transport), Sim);
        }
        String Error;
        auto Result = NetDriver::Create(std::move(Transport), std::move(Desc), Error);
        REQUIRE(Result != nullptr);
        REQUIRE(Result->Start());
        return Result;
    };
    auto Server = MakeDriver(FromServer, true);
    auto Client = MakeDriver(FromClient, false);
    const auto Connection = Client->Connect(Server->LocalEndpoint());
    std::shared_ptr<NetConnection> OnServer;
    std::vector<uint32> Arrived;
    uint32 Next = 0;
    // A slow machine only makes it longer
    for (uint32 Count = 0; Count < 20'000 && Arrived.size() < 100; ++Count)
    {
        Server->Receive();
        Client->Receive();
        NetEvent Event;
        while (Server->PollEvent(Event))
        {
            OnServer = Event.Connection;
        }
        NetMessage Message;
        while (OnServer != nullptr && static_cast<MessageStream&>(OnServer->Stream(1)).Poll(Message))
        {
            Arrived.push_back(NumberOf(Message));
        }
        if (Next < 100)
        {
            Next += static_cast<MessageStream&>(Connection->Stream(1)).Send(0, NumberMessage(Next, 300)) ? 1 : 0;
        }
        Server->Send();
        Client->Send();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::vector<uint32> All(100);
    std::iota(All.begin(), All.end(), 0);
    CHECK(Arrived == All);
    Client.reset();
    for (uint32 Count = 0; Count < 20'000 && OnServer != nullptr && OnServer->IsOpen(); ++Count)
    {
        Server->Receive();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE(OnServer != nullptr);
    // The three packets can all be lost, and then it takes longer
    const bool IsEnd =
        OnServer->DisconnectReason() == Reason::RemoteRequest || OnServer->DisconnectReason() == Reason::TimedOut;
    CHECK(IsEnd);
    Server.reset();
    // The client ended with acked packets in its queue, which it did not read. The server read all before the end
    CheckReports(*FromServer, *FromServer, true, false);
    CheckReports(*FromClient, *FromServer, true);
}

TEST_CASE("A driver refuses a description that it cannot use", "[NetCore][NetDriver]")
{
    const auto Network = std::make_shared<LoopbackNetwork>();
    NetDriverDesc Desc;
    SECTION("a heartbeat that never comes")
    {
        Desc.Settings.HeartbeatMs = 0;
    }
    SECTION("unstable before the next heartbeat")
    {
        Desc.Settings.UnstableMs = 50;
    }
    SECTION("an end before unstable")
    {
        Desc.Settings.TimeoutMs = 500;
    }
    SECTION("rates in the wrong order")
    {
        Desc.Settings.MinBytesPerSecond = 64 * 1024;
    }
    SECTION("too many facts")
    {
        Desc.SessionFacts.resize(MaxSessionFactsBytes + 1);
    }
    SECTION("too many streams")
    {
        Desc.Streams.resize(MaxNetStreams + 1, RecorderStream::Describe(SilentRecord()));
    }
    SECTION("no channels")
    {
        Desc.Streams.push_back(MessageStream::Describe("Messages", {}));
    }
    SECTION("too many channels")
    {
        Desc.Streams.push_back(MessageStream::Describe(
            "Messages", std::vector<NetChannelMode>(MessageStream::MaxChannels + 1, NetChannelMode::Unreliable)));
    }
    SECTION("payloads that are too large")
    {
        Desc.Streams.push_back(BulkStream::Describe("Bulk", BulkDirection::Both, BulkStream::LargestMaxBytes + 1));
    }
    String Error;
    CHECK(NetDriver::Create(LoopbackTransport::Open(Network), Desc, Error) == nullptr);
    CHECK_FALSE(Error.empty());
}
