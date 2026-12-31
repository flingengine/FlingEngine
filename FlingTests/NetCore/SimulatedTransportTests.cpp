#include "LoopbackTransport.h"
#include "Misc/CommandLine.h"
#include "PlatformTime.h"
#include "SimulatedTransport.h"
#include "Strings/Hash.h"
#include "TransportTestUtils.h"

#include <algorithm>
#include <catch2/catch_all.hpp>
#include <chrono>
#include <iterator>
#include <set>

using namespace Fling;
using namespace std::chrono_literals;

namespace
{
    constexpr int64 MsNs = 1'000'000;

    /** A client behind a bad network, and a server, on a virtual clock. */
    struct SimulatedPair
    {
        PlatformTime::ScopedVirtualClock Virtual;
        std::shared_ptr<LoopbackNetwork> Network = std::make_shared<LoopbackNetwork>(100000);
        std::unique_ptr<LoopbackTransport> Server = LoopbackTransport::Open(Network);
        std::unique_ptr<SimulatedTransport> Client;
        std::vector<uint8> Buffer = std::vector<uint8>(2048);

        explicit SimulatedPair(const NetSimSettings& t_Settings)
            : Client(std::make_unique<SimulatedTransport>(LoopbackTransport::Open(Network), t_Settings))
        {
        }

        int64 NowMs() const { return PlatformTime::NowNanoseconds() / MsNs; }

        void SendToServer(const StringView t_Text)
        {
            REQUIRE(NetTest::SendText(*Client, Server->LocalEndpoint(), t_Text));
        }

        /** Goes on for 1 ms, and gives what the server got at its end. */
        std::vector<String> Step()
        {
            Virtual.Clock().Advance(MsNs);
            Client->Wait(0ns);
            std::vector<String> Texts;
            for (auto& [From, Text] : NetTest::ReceiveTexts(*Server))
            {
                Texts.push_back(std::move(Text));
            }
            return Texts;
        }
    };

    /** One line for each delivery, both ways: the time, the way and the number. */
    String DeliveryList(const NetSimSettings& t_Settings)
    {
        SimulatedPair Pair(t_Settings);
        String List;
        for (int32 Step = 0; Step < 1000; ++Step)
        {
            if (Step < 600)
            {
                const String Number = std::to_string(Step);
                Pair.SendToServer(Number);
                NetTest::SendText(*Pair.Server, Pair.Client->LocalEndpoint(), Number);
            }
            for (const String& Text : Pair.Step())
            {
                List += std::to_string(Pair.NowMs()) + " out " + Text + "\n";
            }
            for (const auto& [From, Text] : NetTest::ReceiveTexts(*Pair.Client))
            {
                List += std::to_string(Pair.NowMs()) + " in " + Text + "\n";
            }
        }
        return List;
    }

    /** What the server gets of the numbers from 0 to t_Count - 1, one each millisecond. */
    std::vector<int32> DeliveredNumbers(const NetSimSettings& t_Settings, const int32 t_Count)
    {
        SimulatedPair Pair(t_Settings);
        std::vector<int32> Numbers;
        for (int32 Step = 0; Step < t_Count + 1000; ++Step)
        {
            if (Step < t_Count)
            {
                Pair.SendToServer(std::to_string(Step));
            }
            for (const String& Text : Pair.Step())
            {
                Numbers.push_back(std::stoi(Text));
            }
        }
        return Numbers;
    }
} // namespace

TEST_CASE("The same seed gives the same delivery list", "[NetCore][Simulated]")
{
    NetSimSettings Settings;
    Settings.LagMs = 100;
    Settings.JitterMs = 20;
    Settings.LossPercent = 10.0f;
    Settings.DuplicatePercent = 5.0f;
    Settings.ReorderPercent = 5.0f;
    Settings.BytesPerSecond = 40'000;
    Settings.Seed = 7;

    const String First = DeliveryList(Settings);
    CHECK(DeliveryList(Settings) == First);
    // Also on every platform and compiler
    CHECK(HashText(First) == 0x96332ef24ab26631ull);

    Settings.Seed = 8;
    CHECK(DeliveryList(Settings) != First);
}

TEST_CASE("Settings of zero change nothing", "[NetCore][Simulated]")
{
    SimulatedPair Pair({});
    Pair.SendToServer("a");
    Pair.SendToServer("b");
    CHECK(NetTest::ReceiveTexts(*Pair.Server).size() == 2);
    NetTest::SendText(*Pair.Server, Pair.Client->LocalEndpoint(), "c");
    const auto AtClient = NetTest::ReceiveTexts(*Pair.Client);
    REQUIRE(AtClient.size() == 1);
    CHECK(AtClient[0].first == Pair.Server->LocalEndpoint());
}

TEST_CASE("Lag is for the round trip, exactly", "[NetCore][Simulated]")
{
    NetSimSettings Settings;
    Settings.LagMs = 100;
    SimulatedPair Pair(Settings);
    Pair.SendToServer("ping");
    int64 ArrivedMs = -1;
    for (int32 Step = 0; Step < 200; ++Step)
    {
        if (!Pair.Step().empty())
        {
            CHECK(Pair.NowMs() == 50);
            NetTest::SendText(*Pair.Server, Pair.Client->LocalEndpoint(), "pong");
        }
        if (!NetTest::ReceiveTexts(*Pair.Client).empty())
        {
            ArrivedMs = Pair.NowMs();
        }
    }
    CHECK(ArrivedMs == 100);
}

TEST_CASE("Jitter adds up to its value and keeps the order", "[NetCore][Simulated]")
{
    NetSimSettings Settings;
    Settings.LagMs = 40;
    Settings.JitterMs = 60;
    const std::vector<int32> Numbers = DeliveredNumbers(Settings, 500);
    CHECK(Numbers.size() == 500);
    CHECK(std::is_sorted(Numbers.begin(), Numbers.end()));

    // One at a time, so none waits for the one before it
    SimulatedPair Pair(Settings);
    std::set<int64> Delays;
    for (int32 Count = 0; Count < 200; ++Count)
    {
        const int64 SentMs = Pair.NowMs();
        Pair.SendToServer("a");
        while (Pair.Step().empty())
        {
        }
        Delays.insert(Pair.NowMs() - SentMs);
    }
    CHECK(*Delays.begin() >= 20);
    CHECK(*Delays.rbegin() <= 20 + 30);
    CHECK(Delays.size() > 15);
}

TEST_CASE("Loss, duplicates and reordering happen about as often as asked", "[NetCore][Simulated]")
{
    constexpr int32 Count = 4000;
    NetSimSettings Settings;

    SECTION("loss")
    {
        Settings.LossPercent = 30.0f;
        const std::vector<int32> Numbers = DeliveredNumbers(Settings, Count);
        CHECK(Numbers.size() > Count * 0.66);
        CHECK(Numbers.size() < Count * 0.74);
        CHECK(std::is_sorted(Numbers.begin(), Numbers.end()));
    }
    SECTION("all is lost")
    {
        Settings.LossPercent = 100.0f;
        CHECK(DeliveredNumbers(Settings, Count).empty());
    }
    SECTION("duplicates")
    {
        Settings.DuplicatePercent = 10.0f;
        const std::vector<int32> Numbers = DeliveredNumbers(Settings, Count);
        CHECK(Numbers.size() > Count * 1.08);
        CHECK(Numbers.size() < Count * 1.12);
        CHECK(std::set<int32>(Numbers.begin(), Numbers.end()).size() == Count);
    }
    SECTION("reordering")
    {
        Settings.ReorderPercent = 10.0f;
        const std::vector<int32> Numbers = DeliveredNumbers(Settings, Count);
        CHECK(Numbers.size() == Count);
        int32 Late = 0;
        for (std::size_t Index = 1; Index < Numbers.size(); ++Index)
        {
            Late += Numbers[Index] < Numbers[Index - 1] ? 1 : 0;
        }
        CHECK(Late > Count * 0.05);
        CHECK(Late < Count * 0.12);
        CHECK(std::set<int32>(Numbers.begin(), Numbers.end()).size() == Count);
    }
}

TEST_CASE("One setting does not change what another does", "[NetCore][Simulated]")
{
    NetSimSettings Settings;
    Settings.LossPercent = 20.0f;
    const std::vector<int32> WithLoss = DeliveredNumbers(Settings, 500);
    Settings.LagMs = 60;
    Settings.JitterMs = 10;
    Settings.DuplicatePercent = 10.0f;
    Settings.ReorderPercent = 10.0f;
    const std::vector<int32> WithAll = DeliveredNumbers(Settings, 500);
    CHECK(std::set<int32>(WithAll.begin(), WithAll.end()) == std::set<int32>(WithLoss.begin(), WithLoss.end()));
}

TEST_CASE("A narrow pipe delays, then loses", "[NetCore][Simulated]")
{
    NetSimSettings Settings;
    Settings.BytesPerSecond = 100'000;
    SimulatedPair Pair(Settings);

    // 1000 bytes with the header take 10 ms each
    const String Text(972, 'x');
    Pair.SendToServer(Text);
    Pair.SendToServer(Text);
    std::vector<int64> ArrivedMs;
    for (int32 Step = 0; Step < 50; ++Step)
    {
        for (std::size_t Count = Pair.Step().size(); Count > 0; --Count)
        {
            ArrivedMs.push_back(Pair.NowMs());
        }
    }
    CHECK(ArrivedMs == std::vector<int64>{10, 20});

    // 250 ms fit in its buffer: 25 datagrams that wait, and one more that starts at the limit
    for (int32 Count = 0; Count < 100; ++Count)
    {
        Pair.SendToServer(Text);
    }
    std::size_t Arrived = 0;
    for (int32 Step = 0; Step < 2000; ++Step)
    {
        Arrived += Pair.Step().size();
    }
    CHECK(Arrived == 26);
}

TEST_CASE("Wait does not sleep past what is due", "[NetCore][Simulated]")
{
    // On the real clock: the loopback transport would sleep for 20 s
    const auto Network = std::make_shared<LoopbackNetwork>();
    const auto Server = LoopbackTransport::Open(Network);
    NetSimSettings Settings;
    Settings.LagMs = 40;
    SimulatedTransport Client(LoopbackTransport::Open(Network), Settings);
    const auto Start = std::chrono::steady_clock::now();
    REQUIRE(NetTest::SendText(Client, Server->LocalEndpoint(), "a"));
    while (NetTest::ReceiveTexts(*Server).empty())
    {
        Client.Wait(20s);
    }
    CHECK(std::chrono::steady_clock::now() - Start >= 20ms);
    CHECK(std::chrono::steady_clock::now() - Start < 15s);
}

TEST_CASE("The text of the network simulation settings", "[NetCore][Simulated]")
{
    NetSimSettings Settings;
    String Error;
    REQUIRE(NetSimSettings::Parse(
        "lag=100,jitter=10,loss=5,dup=1.5,reorder=2,rate=65536,seed=18446744073709551615", Settings, Error));
    CHECK(Settings.LagMs == 100);
    CHECK(Settings.JitterMs == 10);
    CHECK(Settings.LossPercent == 5.0f);
    CHECK(Settings.DuplicatePercent == 1.5f);
    CHECK(Settings.ReorderPercent == 2.0f);
    CHECK(Settings.BytesPerSecond == 65536);
    CHECK(Settings.Seed == 18446744073709551615ull);

    // What is not named has its default, not the value from before
    REQUIRE(NetSimSettings::Parse("loss=50", Settings, Error));
    CHECK(Settings.LagMs == 0);

    for (const StringView Bad : {"lag",
                                 "lag=",
                                 "lag=-1",
                                 "lag=10001",
                                 "lag=1x",
                                 "loss=101",
                                 "loss=-1",
                                 "loss=nan",
                                 "loss=5%",
                                 "rate=4294967296",
                                 "speed=1",
                                 "lag=1,,loss=1",
                                 "=1",
                                 "true"})
    {
        CAPTURE(Bad);
        Error.clear();
        CHECK_FALSE(NetSimSettings::Parse(Bad, Settings, Error));
        CHECK_FALSE(Error.empty());
        CHECK(Settings.LossPercent == 50.0f);
    }
}

TEST_CASE("The --net-sim flag of the command line", "[NetCore][Simulated]")
{
    NetSimSettings Settings;
    String Error;
    bool Enabled = true;

    CommandLine Without;
    const char* NoArgs[] = {"game"};
    Without.Init(1, NoArgs);
    CHECK(NetSimSettings::FromCommandLine(Without, Settings, Enabled, Error));
    CHECK_FALSE(Enabled);

    CommandLine With;
    const char* Args[] = {"game", "--net-sim", "lag=80,loss=5"};
    With.Init(static_cast<int32>(std::size(Args)), Args);
#ifdef FLING_SHIPPING
    CHECK_FALSE(NetSimSettings::FromCommandLine(With, Settings, Enabled, Error));
    CHECK_FALSE(Enabled);
#else
    CHECK(NetSimSettings::FromCommandLine(With, Settings, Enabled, Error));
    CHECK(Enabled);
    CHECK(Settings.LagMs == 80);

    CommandLine Bad;
    const char* BadArgs[] = {"game", "--net-sim"};
    Bad.Init(static_cast<int32>(std::size(BadArgs)), BadArgs);
    CHECK_FALSE(NetSimSettings::FromCommandLine(Bad, Settings, Enabled, Error));
    CHECK_FALSE(Enabled);
#endif
}
