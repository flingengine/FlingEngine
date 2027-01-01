#include "HostResolver.h"
#include "Threading/Event.h"

#include <atomic>
#include <catch2/catch_all.hpp>
#include <chrono>
#include <thread>

using namespace Fling;
using namespace std::chrono_literals;

namespace
{
    /** Polls until an answer comes. The lookups of these tests end at once. */
    HostResult WaitForAnswer(HostResolver& t_Resolver)
    {
        HostResult Answer;
        const auto End = std::chrono::steady_clock::now() + 20s;
        while (!t_Resolver.Poll(Answer))
        {
            REQUIRE(std::chrono::steady_clock::now() < End);
            std::this_thread::sleep_for(1ms);
        }
        return Answer;
    }
} // namespace

TEST_CASE("An address needs no lookup", "[NetCore][HostResolver]")
{
    std::atomic<bool> AskedTheOs = false;
    HostResolver Resolver(
        [&AskedTheOs](StringView, String&)
        {
            AskedTheOs = true;
            return std::vector<IpAddress>{};
        });
    HostResult Answer;

    const StringView Text = GENERATE(StringView("1.2.3.4"), StringView("::1"), StringView("[::1]"));
    const uint32 Request = Resolver.Resolve(Text, 80);
    CHECK(Request != 0);
    REQUIRE(Resolver.Poll(Answer));
    CHECK(Answer.Request == Request);
    REQUIRE(Answer.Endpoints.size() == 1);
    CHECK(Answer.Endpoints[0].Port == 80);
    CHECK_FALSE(Resolver.Poll(Answer));
    CHECK_FALSE(AskedTheOs);
}

TEST_CASE("A lookup gives each address once, in order", "[NetCore][HostResolver]")
{
    HostResolver Resolver(
        [](const StringView t_Host, String&)
        {
            if (t_Host != "game.example")
            {
                return std::vector<IpAddress>{};
            }
            const IpAddress First = IpAddress::FromV4(9, 0, 0, 1);
            const IpAddress Second = IpAddress::FromV4(1, 0, 0, 1);
            return std::vector<IpAddress>{First, Second, First};
        });
    const uint32 Request = Resolver.Resolve("game.example", 7777);
    const HostResult Answer = WaitForAnswer(Resolver);
    CHECK(Answer.Request == Request);
    CHECK(Answer.Error.empty());
    CHECK(Answer.Endpoints ==
          std::vector<NetEndpoint>{{IpAddress::FromV4(9, 0, 0, 1), 7777}, {IpAddress::FromV4(1, 0, 0, 1), 7777}});
}

TEST_CASE("A lookup that fails says why", "[NetCore][HostResolver]")
{
    std::atomic<int32> Lookups = 0;
    HostResolver Resolver(
        [&Lookups](const StringView t_Host, String& t_OutError) -> std::vector<IpAddress>
        {
            ++Lookups;
            if (t_Host == "missing.example")
            {
                t_OutError = "no such host";
            }
            return {};
        });

    Resolver.Resolve("missing.example", 1);
    HostResult Answer = WaitForAnswer(Resolver);
    CHECK(Answer.Endpoints.empty());
    CHECK(Answer.Error == "no such host");

    // No address and no error is an error too
    Resolver.Resolve("empty.example", 1);
    CHECK_FALSE(WaitForAnswer(Resolver).Error.empty());
    CHECK(Lookups == 2);

    // Not a name: the OS is not asked
    for (const String& Bad : {String(), String(254, 'a'), String("a\0b", 3)})
    {
        Resolver.Resolve(Bad, 1);
        REQUIRE(Resolver.Poll(Answer));
        CHECK(Answer.Endpoints.empty());
        CHECK_FALSE(Answer.Error.empty());
    }
    CHECK(Lookups == 2);
}

TEST_CASE("A slow lookup does not hold up the caller or another lookup", "[NetCore][HostResolver]")
{
    Event Release(EventReset::Manual);
    HostResolver Resolver(
        [&Release](const StringView t_Host, String&)
        {
            if (t_Host == "slow.example")
            {
                Release.Wait();
            }
            return std::vector<IpAddress>{IpAddress::Loopback()};
        });

    // When a REQUIRE fails, the destructor of Resolver must not wait for lookups that nobody releases
    struct ReleaseAtEnd
    {
        Event& Target;
        ~ReleaseAtEnd() { Target.Signal(); }
    } const Guard{Release};

    const uint32 Slow = Resolver.Resolve("slow.example", 1);
    const uint32 Cancelled = Resolver.Resolve("slow.example", 2);
    const uint32 Fast = Resolver.Resolve("fast.example", 3);
    CHECK(WaitForAnswer(Resolver).Request == Fast);
    Resolver.Cancel(Cancelled);
    Resolver.Cancel(12345);

    HostResult Answer;
    CHECK_FALSE(Resolver.Poll(Answer));
    Release.Signal();
    CHECK(WaitForAnswer(Resolver).Request == Slow);

    // The answer of the cancelled one never comes
    std::this_thread::sleep_for(20ms);
    CHECK_FALSE(Resolver.Poll(Answer));

    // An answer that is ready can be cancelled too
    Resolver.Cancel(Resolver.Resolve("1.2.3.4", 1));
    CHECK_FALSE(Resolver.Poll(Answer));

    // The destructor joins a lookup that nobody waited for
    Resolver.Resolve("slow.example", 4);
}
