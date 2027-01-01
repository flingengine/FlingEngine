#include "IpAddress.h"
#include "NetEndpoint.h"

#include <catch2/catch_all.hpp>

using namespace Fling;

namespace
{
    struct ParseCase
    {
        StringView Text;
        /** How ToString writes it. Empty: it must not parse. */
        StringView Canonical;
    };
} // namespace

TEST_CASE("Addresses parse to one form, and bad ones do not parse", "[NetCore][IpAddress]")
{
    const ParseCase Case = GENERATE(values<ParseCase>({
        {"0.0.0.0", "0.0.0.0"},
        {"1.2.3.4", "1.2.3.4"},
        {"255.255.255.255", "255.255.255.255"},
        {"::", "::"},
        {"::1", "::1"},
        {"1::", "1::"},
        {"2001:db8::1", "2001:db8::1"},
        {"2001:DB8:0:0:0:0:0:1", "2001:db8::1"},
        {"2001:0db8:0000:0000:0001:0000:0000:0001", "2001:db8::1:0:0:1"},
        {"2001:db8:0:1:1:1:1:1", "2001:db8:0:1:1:1:1:1"},
        {"1:2:3:4:5:6:7:8", "1:2:3:4:5:6:7:8"},
        {"1:2:3:4:5:6:7::", "1:2:3:4:5:6:7:0"},
        {"::2:3:4:5:6:7:8", "0:2:3:4:5:6:7:8"},
        {"0:0:1:0:0:0:1:0", "0:0:1::1:0"},
        {"ffff:ffff:ffff:ffff:ffff:ffff:ffff:ffff", "ffff:ffff:ffff:ffff:ffff:ffff:ffff:ffff"},
        {"::ffff:1.2.3.4", "1.2.3.4"},
        {"::ffff:102:304", "1.2.3.4"},
        {"64:ff9b::1.2.3.4", "64:ff9b::102:304"},
        {"1:2:3:4:5:6:1.2.3.4", "1:2:3:4:5:6:102:304"},

        {"", ""},
        {" 1.2.3.4", ""},
        {"1.2.3.4 ", ""},
        {"1.2.3", ""},
        {"1.2.3.4.5", ""},
        {"1.2.3.", ""},
        {".1.2.3", ""},
        {"1..2.3", ""},
        {"256.1.1.1", ""},
        {"1.2.3.99999999999999999999", ""},
        {"01.2.3.4", ""},
        {"+1.2.3.4", ""},
        {"-1.2.3.4", ""},
        {"0x1.2.3.4", ""},
        {"localhost", ""},
        {":", ""},
        {":::", ""},
        {"1:", ""},
        {":1", ""},
        {"1:2:3:4:5:6:7", ""},
        {"1:2:3:4:5:6:7:", ""},
        {"1:2:3:4:5:6:7:8:9", ""},
        {"1:2:3:4:5:6:7:8:", ""},
        {"1:2:3:4:5:6:7:8::", ""},
        {"1:2:3:4::5:6:7:8", ""},
        {"1::2::3", ""},
        {"12345::", ""},
        {"g::", ""},
        {"fe80::1%eth0", ""},
        {"[::1]", ""},
        {"::1.2.3", ""},
        {"1.2.3.4::", ""},
        {"1:2:3:4:5:6:7:1.2.3.4", ""},
        {"::1.2.3.4:5", ""},
    }));
    CAPTURE(Case.Text);

    const std::optional<IpAddress> Address = IpAddress::Parse(Case.Text);
    REQUIRE(Address.has_value() == !Case.Canonical.empty());
    if (Address.has_value())
    {
        CHECK(Address->ToString() == Case.Canonical);
        CHECK(IpAddress::Parse(Address->ToString()) == Address);
    }
}

TEST_CASE("A text with a zero in it is not an address", "[NetCore][IpAddress]")
{
    CHECK_FALSE(IpAddress::Parse(StringView("1.2.3.4\0", 8)).has_value());
    CHECK_FALSE(IpAddress::Parse(StringView("::1\0", 4)).has_value());
}

TEST_CASE("The kinds of addresses", "[NetCore][IpAddress]")
{
    CHECK(IpAddress::Loopback().ToString() == "127.0.0.1");
    CHECK(IpAddress::Loopback().IsLoopback());
    CHECK(IpAddress::Parse("127.9.9.9")->IsLoopback());
    CHECK(IpAddress::Parse("::1")->IsLoopback());
    CHECK_FALSE(IpAddress::Parse("::2")->IsLoopback());
    CHECK_FALSE(IpAddress::Parse("128.0.0.1")->IsLoopback());
    CHECK_FALSE(IpAddress::Any().IsLoopback());

    CHECK(IpAddress::FromV4(1, 2, 3, 4) == IpAddress::Parse("1.2.3.4"));
    CHECK(IpAddress::FromV4(0, 0, 0, 0).IsV4());
    CHECK_FALSE(IpAddress::Any().IsV4());
    CHECK_FALSE(IpAddress::Parse("::1.2.3.4")->IsV4());
}

TEST_CASE("Endpoints parse with a port, and bad ones do not parse", "[NetCore][IpAddress]")
{
    const ParseCase Case = GENERATE(values<ParseCase>({
        {"1.2.3.4:7777", "1.2.3.4:7777"},
        {"[::1]:7777", "[::1]:7777"},
        {"[2001:DB8:0::1]:1", "[2001:db8::1]:1"},
        {"[::ffff:1.2.3.4]:80", "1.2.3.4:80"},
        {"0.0.0.0:0", "0.0.0.0:0"},
        {"1.2.3.4:65535", "1.2.3.4:65535"},

        {"", ""},
        {":", ""},
        {"1.2.3.4", ""},
        {"1.2.3.4:", ""},
        {"1.2.3.4:65536", ""},
        {"1.2.3.4:99999999999999999999", ""},
        {"1.2.3.4:-1", ""},
        {"1.2.3.4:+1", ""},
        {"1.2.3.4: 1", ""},
        {"1.2.3.4:1x", ""},
        {":80", ""},
        {"::1", ""},
        {"::1:80", ""},
        {"[::1]", ""},
        {"[::1]80", ""},
        {"[]:80", ""},
        {"[:80", ""},
        {"[1.2.3.4]:80", ""},
        {"localhost:80", ""},
    }));
    CAPTURE(Case.Text);

    const std::optional<NetEndpoint> Endpoint = NetEndpoint::Parse(Case.Text);
    REQUIRE(Endpoint.has_value() == !Case.Canonical.empty());
    if (Endpoint.has_value())
    {
        CHECK(Endpoint->ToString() == Case.Canonical);
        CHECK(NetEndpoint::Parse(Endpoint->ToString()) == Endpoint);
    }
}
