#include "HttpClient.h"
#include "HttpTestServer.h"
#include "Platform.h"
#include "PlatformTime.h"

#include <algorithm>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstdlib>
#include <functional>
#include <map>
#include <set>
#include <thread>

using namespace Fling;
using namespace Fling::Tests;

namespace
{
    std::vector<uint8> BytesOf(const StringView t_Text)
    {
        return {t_Text.begin(), t_Text.end()};
    }

    /** The first answer, or nothing after t_Limit of real time. */
    std::optional<HttpResponse> WaitFor(HttpClient& t_Client,
                                        const HttpHandle t_Handle,
                                        const std::chrono::milliseconds t_Limit = std::chrono::seconds(30))
    {
        const auto End = std::chrono::steady_clock::now() + t_Limit;
        while (std::chrono::steady_clock::now() < End)
        {
            HttpHandle Handle = 0;
            HttpResponse Response;
            if (t_Client.Poll(Handle, Response))
            {
                CHECK(Handle == t_Handle);
                return Response;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return std::nullopt;
    }

    HttpResponse Ask(HttpClient& t_Client, HttpRequest t_Request)
    {
        const HttpHandle Handle = t_Client.Send(std::move(t_Request));
        CHECK(Handle != 0);
        std::optional<HttpResponse> Response = WaitFor(t_Client, Handle);
        REQUIRE(Response.has_value());
        INFO(Response->ErrorText);
        // An error never comes with a part of an answer
        if (Response->Error != HttpError::None)
        {
            CHECK(Response->Status == 0);
            CHECK(Response->Headers.empty());
            CHECK(Response->Body.empty());
            CHECK_FALSE(Response->ErrorText.empty());
        }
        return std::move(*Response);
    }

    /** A server that gives the same bytes to each request, and keeps the last request. */
    struct FixedServer
    {
        explicit FixedServer(String t_Answer)
            : Answer(std::move(t_Answer)),
              Server(
                  [this](HttpTestPeer& t_Peer)
                  {
                      Request = t_Peer.ReadRequest();
                      t_Peer.Send(Answer);
                      t_Peer.Finish();
                  })
        {
            REQUIRE(Server.IsOpen());
        }

        String Answer;
        /** Read it only after the answer has arrived. */
        String Request;
        HttpTestServer Server;
    };

    /** Calls t_Fn until it gives true. False when it took too long. */
    bool WaitUntil(const std::function<bool()>& t_Fn)
    {
        const auto End = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!t_Fn())
        {
            if (std::chrono::steady_clock::now() > End)
            {
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return true;
    }

    /** A server that never ends an answer. It starts one for "/half". */
    struct SilentServer
    {
        SilentServer()
            : Server(
                  [this](HttpTestPeer& t_Peer)
                  {
                      const String Text = t_Peer.ReadRequest();
                      Requests += Text.empty() ? 0 : 1;
                      if (Text.starts_with("GET /half"))
                      {
                          t_Peer.Send("HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nabc");
                      }
                      Closed += t_Peer.WaitForClose() ? 1 : 0;
                  })
        {
            REQUIRE(Server.IsOpen());
        }

        std::atomic<uint32> Requests{0};
        /** The connections that the client closed. */
        std::atomic<uint32> Closed{0};
        HttpTestServer Server;
    };

    /** The header lines of a request, without the order. */
    std::multiset<String> LinesOf(const StringView t_Request)
    {
        std::multiset<String> Lines;
        std::size_t Start = 0;
        for (std::size_t End = t_Request.find("\r\n"); End != StringView::npos && End > Start;
             End = t_Request.find("\r\n", Start))
        {
            Lines.emplace(t_Request.substr(Start, End - Start));
            Start = End + 2;
        }
        return Lines;
    }
} // namespace

TEST_CASE("HTTP: a request and its answer", "[NetCore][Http]")
{
    FixedServer Test("HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nX-Two: a\r\nx-two:  b \r\nContent-Length: 5\r\n"
                     "Connection: close\r\n\r\nhello");
    HttpClient Client;

    SECTION("Get")
    {
        HttpRequest Request;
        Request.Url = Test.Server.Url("/a/b%20c?d=1&e=%2F");
        Request.Headers = {{"X-Token", "a: b;c"}, {"Accept", "text/plain"}};
        const HttpResponse Response = Ask(Client, Request);
        CHECK(Response.Error == HttpError::None);
        CHECK(Response.Status == 200);
        CHECK(Response.Body == BytesOf("hello"));
        REQUIRE(Response.FindHeader("content-TYPE") != nullptr);
        CHECK(*Response.FindHeader("content-TYPE") == "text/plain");
        CHECK(*Response.FindHeader("X-Two") == "a");
        CHECK(std::ranges::count_if(Response.Headers, [](const HttpHeader& t_Item) { return t_Item.Value == "b"; }) ==
              1);
        CHECK(Response.FindHeader("X-Three") == nullptr);

        // Not changed on the way, and nothing that we did not ask for
        const std::multiset<String> Lines = LinesOf(Test.Request);
        CHECK(Lines.contains("GET /a/b%20c?d=1&e=%2F HTTP/1.1"));
        CHECK(Lines.contains("Host: 127.0.0.1:" + std::to_string(Test.Server.Port())));
        CHECK(Lines.contains("X-Token: a: b;c"));
        CHECK(Lines.contains("Accept: text/plain"));
        for (const String& Line : Lines)
        {
            INFO(Line);
            CHECK_FALSE(Line.starts_with("User-Agent"));
            CHECK_FALSE(Line.starts_with("Cookie"));
            CHECK_FALSE(Line.starts_with("Content-Type"));
        }
    }
    SECTION("A body of bytes")
    {
        const auto [Method, Name] = GENERATE(table<HttpMethod, StringView>({{HttpMethod::Post, "POST"},
                                                                            {HttpMethod::Put, "PUT"},
                                                                            {HttpMethod::Patch, "PATCH"},
                                                                            {HttpMethod::Delete, "DELETE"}}));
        HttpRequest Request;
        Request.Method = Method;
        Request.Url = Test.Server.Url("/put");
        Request.Headers = {{"Content-Type", "application/json"}};
        Request.Body = {0, 1, 255, '\r', '\n', 0};
        const HttpResponse Response = Ask(Client, Request);
        CHECK(Response.Status == 200);
        CHECK(Test.Request.starts_with(String(Name) + " /put HTTP/1.1\r\n"));
        const std::multiset<String> Lines = LinesOf(Test.Request);
        CHECK(Lines.contains("Content-Length: 6"));
        CHECK(Lines.contains("Content-Type: application/json"));
        CHECK(BytesOf(Test.Request.substr(Test.Request.find("\r\n\r\n") + 4)) == Request.Body);
    }
    SECTION("Post with no body and no content type")
    {
        HttpRequest Request;
        Request.Method = HttpMethod::Post;
        Request.Url = Test.Server.Url("/");
        CHECK(Ask(Client, Request).Status == 200);
        CHECK(Test.Request.starts_with("POST / HTTP/1.1\r\n"));
        CHECK(LinesOf(Test.Request).contains("Content-Length: 0"));
        CHECK(Test.Request.find("Content-Type") == String::npos);
        CHECK(Test.Request.find("Accept") == String::npos);
    }
    SECTION("The name localhost, and a large body")
    {
        HttpRequest Request;
        Request.Method = HttpMethod::Post;
        Request.Url = "HTTP://LocalHost:" + std::to_string(Test.Server.Port());
        Request.Body.assign(3 * 1024 * 1024, 'x');
        CHECK(Ask(Client, Request).Status == 200);
        CHECK(Test.Request.starts_with("POST / HTTP/1.1\r\n"));
        CHECK(Test.Request.find("Expect") == String::npos);
        CHECK(Test.Request.ends_with(String(3 * 1024 * 1024, 'x')));
    }
}

TEST_CASE("HTTP: answers of each kind", "[NetCore][Http]")
{
    struct Case
    {
        StringView Name;
        StringView Answer;
        HttpError Error;
        int32 Status;
        StringView Body;
        HttpMethod Method = HttpMethod::Get;
    };
    const Case Item = GENERATE(
        Case{"not found", "HTTP/1.1 404 Not Found\r\nContent-Length: 2\r\n\r\nno", HttpError::None, 404, "no"},
        Case{"server error", "HTTP/1.1 500 Oops\r\nContent-Length: 0\r\n\r\n", HttpError::None, 500, ""},
        Case{"no body", "HTTP/1.1 204 No Content\r\n\r\n", HttpError::None, 204, ""},
        Case{"a redirect is not followed",
             "HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:1/\r\nContent-Length: 0\r\n\r\n",
             HttpError::None,
             302,
             ""},
        Case{"a log in is not tried",
             "HTTP/1.1 401 No\r\nWWW-Authenticate: Basic realm=\"x\"\r\nContent-Length: 0\r\n\r\n",
             HttpError::None,
             401,
             ""},
        Case{"chunks",
             "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n2\r\nde\r\n0\r\n\r\n",
             HttpError::None,
             200,
             "abcde"},
        Case{"until the connection ends", "HTTP/1.1 200 OK\r\n\r\nabc", HttpError::None, 200, "abc"},
        Case{"a compressed body stays as it is",
             "HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\nContent-Length: 3\r\n\r\nabc",
             HttpError::None,
             200,
             "abc"},
        Case{"head", "HTTP/1.1 200 OK\r\nContent-Length: 1000\r\n\r\n", HttpError::None, 200, "", HttpMethod::Head},
        Case{"a header after the body is not the status",
             "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n0\r\nX-Status: HTTP/1.1 404 x\r\n\r\n",
             HttpError::None,
             200,
             ""},
        Case{"too short", "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nabc", HttpError::Failed, 0, ""},
        Case{"nothing", "", HttpError::Failed, 0, ""});
    INFO(Item.Name);
    FixedServer Test{String(Item.Answer)};
    HttpClient Client;
    HttpRequest Request;
    Request.Method = Item.Method;
    Request.Url = Test.Server.Url("/");
    const HttpResponse Response = Ask(Client, Request);
    INFO(Response.ErrorText);
    CHECK(Response.Error == Item.Error);
    CHECK(Response.Status == Item.Status);
    CHECK(Response.Body == BytesOf(Item.Body));
    if (Item.Status == 302)
    {
        REQUIRE(Response.FindHeader("Location") != nullptr);
        CHECK(*Response.FindHeader("Location") == "http://127.0.0.1:1/");
    }
}

TEST_CASE("HTTP: a status line after the body is not the status", "[NetCore][Http]")
{
    // That line is not a valid header. WinHTTP refuses the answer, and libcurl ignores the line
    FixedServer Test("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n0\r\nHTTP/1.1 404 x: y\r\n\r\n");
    HttpClient Client;
    HttpRequest Request;
    Request.Url = Test.Server.Url("/");
    const HttpResponse Response = Ask(Client, Request);
    INFO(Response.ErrorText);
#if FLING_WINDOWS
    const bool MayRefuse = true;
#else
    const bool MayRefuse = false;
#endif
    if (MayRefuse && Response.Error != HttpError::None)
    {
        CHECK(Response.Error == HttpError::Failed);
        return;
    }
    CHECK(Response.Error == HttpError::None);
    CHECK(Response.Status == 200);
    CHECK(Response.Body.empty());
}

TEST_CASE("HTTP: the server gets the path as it was given", "[NetCore][Http]")
{
    const String Target = GENERATE(as<String>{},
                                   "/a//b",
                                   "//a",
                                   "/a/",
                                   "/a%2Fb%2fc",
                                   "/%41",
                                   "/a%2e",
                                   "/.a/..b/c../...",
                                   "/a;b=c,d:e@f!$&'()*+~",
                                   "/a?",
                                   "/a??b",
                                   "/a?b=/../c/./d",
                                   "/a?b=%2e%2E%20+");
    FixedServer Test("HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n");
    HttpClient Client;
    HttpRequest Request;
    Request.Url = Test.Server.Url(Target);
    CHECK(Ask(Client, Request).Status == 200);
    CHECK(Test.Request.substr(0, Test.Request.find("\r\n")) == "GET " + Target + " HTTP/1.1");
}

// WinHTTP of Wine gives error 12152: it reads the first answer while it still sends
TEST_CASE("HTTP: an answer that comes before the real one", "[NetCore][Http]")
{
    FixedServer Test("HTTP/1.1 100 Continue\r\nX-Early: 1\r\n\r\nHTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok");
    HttpClient Client;
    HttpRequest Request;
    Request.Url = Test.Server.Url("/");
    const HttpResponse Response = Ask(Client, Request);
    CHECK(Response.Status == 200);
    CHECK(Response.Body == BytesOf("ok"));
    CHECK(Response.FindHeader("X-Early") == nullptr);
}

// WinHTTP of Wine takes this for a complete answer
TEST_CASE("HTTP: an answer that ends before its last chunk", "[NetCore][Http]")
{
    FixedServer Test("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n");
    HttpClient Client;
    HttpRequest Request;
    Request.Url = Test.Server.Url("/");
    CHECK(Ask(Client, Request).Error == HttpError::Failed);
}

TEST_CASE("HTTP: text in a header that is not ASCII", "[NetCore][Http]")
{
    FixedServer Test("HTTP/1.1 200 OK\r\nX-Name: J\xC3\xB6rg \xC3\xB6\xC3\xB6\r\nX-Status: HTTP/1.1 404 x\r\n"
                     "X-Empty:\r\nContent-Length: 0\r\n\r\n");
    HttpClient Client;
    HttpRequest Request;
    Request.Url = Test.Server.Url("/");
    Request.Headers = {{"X-Empty", ""}, {"X-Blank", " "}};
    const HttpResponse Response = Ask(Client, Request);
    CHECK(Response.Status == 200);
    REQUIRE(Response.FindHeader("X-Name") != nullptr);
    CHECK(*Response.FindHeader("X-Name") == "J?rg ?");
    REQUIRE(Response.FindHeader("X-Status") != nullptr);
    CHECK(*Response.FindHeader("X-Status") == "HTTP/1.1 404 x");
    REQUIRE(Response.FindHeader("X-Empty") != nullptr);
    CHECK(Response.FindHeader("X-Empty")->empty());
    // Sent, with no value
    CHECK(Test.Request.find("\r\nX-Empty:") != String::npos);
    CHECK(Test.Request.find("\r\nX-Blank:") != String::npos);
}

TEST_CASE("HTTP: a request is never sent twice", "[NetCore][Http]")
{
    // The server would keep the connection of the first answer open. Then it does the second request, and the
    // connection breaks before the answer
    std::atomic<uint32> Gets{0};
    std::atomic<uint32> Others{0};
    HttpTestServer Server(
        [&](HttpTestPeer& t_Peer)
        {
            while (true)
            {
                const String Text = t_Peer.ReadRequest();
                if (!Text.starts_with("GET /first"))
                {
                    Others += Text.empty() ? 0 : 1;
                    t_Peer.Close();
                    return;
                }
                ++Gets;
                t_Peer.Send("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok");
            }
        });
    REQUIRE(Server.IsOpen());
    HttpClient Client;
    HttpRequest Request;
    Request.Url = Server.Url("/first");
    CHECK(Ask(Client, Request).Status == 200);

    Request.Method = GENERATE(HttpMethod::Get, HttpMethod::Post, HttpMethod::Delete);
    Request.Url = Server.Url("/buy");
    CHECK(Ask(Client, Request).Error == HttpError::Failed);
    CHECK(Gets == 1);
    CHECK(Others == 1);
}

TEST_CASE("HTTP: a request is not sent again after a 408", "[NetCore][Http]")
{
    FixedServer Test("HTTP/1.1 408 Request Timeout\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
    HttpClient Client;
    HttpRequest Request;
    Request.Method = HttpMethod::Post;
    Request.Url = Test.Server.Url("/buy");
    CHECK(Ask(Client, Request).Status == 408);
    CHECK(Test.Server.ConnectionCount() == 1);
}

TEST_CASE("HTTP: an IPv6 address", "[NetCore][Http]")
{
    HttpTestServer Server(
        [](HttpTestPeer& t_Peer)
        {
            const String Text = t_Peer.ReadRequest();
            const bool IsRight = Text.find("\r\nHost: [::1]:") != String::npos;
            t_Peer.Send(IsRight ? "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n"
                                : "HTTP/1.1 400 Bad\r\nContent-Length: 0\r\n\r\n");
            t_Peer.Finish();
        },
        *IpAddress::Parse("::1"));
    if (!Server.IsOpen())
    {
        SKIP("This machine has no IPv6");
    }
    HttpClient Client;
    HttpRequest Request;
    Request.Url = "http://[::1]:" + std::to_string(Server.Port()) + "/";
    CHECK(Ask(Client, Request).Status == 200);
}

TEST_CASE("HTTP: the limits of an answer", "[NetCore][Http]")
{
    HttpClient Client;
    HttpRequest Request;
    Request.MaxResponseBytes = 1000;
    const String Body(1000, 'x');

    SECTION("exactly the largest body")
    {
        FixedServer Test("HTTP/1.1 200 OK\r\nContent-Length: 1000\r\n\r\n" + Body);
        Request.Url = Test.Server.Url("/");
        CHECK(Ask(Client, Request).Body.size() == 1000);
    }
    SECTION("one byte more")
    {
        FixedServer Test("HTTP/1.1 200 OK\r\nContent-Length: 1001\r\n\r\n" + Body + "x");
        Request.Url = Test.Server.Url("/");
        CHECK(Ask(Client, Request).Error == HttpError::TooLarge);
    }
    SECTION("a body with no end, of a server that does not tell the size")
    {
        HttpTestServer Server(
            [](HttpTestPeer& t_Peer)
            {
                t_Peer.ReadRequest();
                t_Peer.Send("HTTP/1.1 200 OK\r\n\r\n" + String(64 * 1024, 'x'));
                t_Peer.WaitForClose();
            });
        Request.Url = Server.Url("/");
        CHECK(Ask(Client, Request).Error == HttpError::TooLarge);
    }
    SECTION("headers")
    {
        String Headers;
        for (uint32 Index = 0; Index < 90; ++Index)
        {
            Headers += "X-" + std::to_string(Index) + ": " + String(1000, 'h') + "\r\n";
        }
        FixedServer Test("HTTP/1.1 200 OK\r\n" + Headers + "Content-Length: 0\r\n\r\n");
        Request.Url = Test.Server.Url("/");
        CHECK(Ask(Client, Request).Error == HttpError::TooLarge);
    }
}

TEST_CASE("HTTP: a server that does not answer", "[NetCore][Http]")
{
    SilentServer Test;

    SECTION("Timeout, by the clock of the engine")
    {
        PlatformTime::ScopedVirtualClock Clock{0};
        HttpClient Client;
        HttpRequest Request;
        Request.Timeout = std::chrono::minutes(5);
        Request.Url = Test.Server.Url(GENERATE("/", "/half"));
        const HttpHandle Handle = Client.Send(Request);
        REQUIRE(WaitUntil([&]() { return Test.Requests == 1; }));
        Clock.Clock().Advance(std::chrono::nanoseconds(Request.Timeout).count() - 1);
        CHECK_FALSE(WaitFor(Client, Handle, std::chrono::milliseconds(100)).has_value());
        Clock.Clock().Advance(1);
        const std::optional<HttpResponse> Response = WaitFor(Client, Handle);
        REQUIRE(Response.has_value());
        CHECK(Response->Error == HttpError::Timeout);
        CHECK(Response->Body.empty());
    }
    SECTION("Cancel")
    {
        HttpClient Client;
        HttpRequest Request;
        Request.Url = Test.Server.Url("/");
        const HttpHandle Handle = Client.Send(Request);
        REQUIRE(WaitUntil([&]() { return Test.Requests == 1; }));
        Client.Cancel(Handle);
        Client.Cancel(Handle);
        Client.Cancel(12345);
        CHECK_FALSE(WaitFor(Client, Handle, std::chrono::milliseconds(50)).has_value());
    }
    SECTION("More requests than can run: the others wait, and their time runs too")
    {
        PlatformTime::ScopedVirtualClock Clock{0};
        HttpClient Client;
        HttpRequest Request;
        Request.Timeout = std::chrono::minutes(5);
        Request.Url = Test.Server.Url("/");
        std::set<HttpHandle> Open;
        for (uint32 Count = 0; Count < HttpClient::MaxRunning + 3; ++Count)
        {
            Open.insert(Client.Send(Request));
        }
        REQUIRE(Open.size() == HttpClient::MaxRunning + 3);
        REQUIRE(WaitUntil([&]() { return Test.Requests == HttpClient::MaxRunning; }));
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        CHECK(Test.Requests == HttpClient::MaxRunning);
        // A place for the first one that waits
        Client.Cancel(*Open.begin());
        Open.erase(Open.begin());
        CHECK(WaitUntil([&]() { return Test.Requests == HttpClient::MaxRunning + 1; }));
        // The last one never gets a place
        Clock.Clock().Advance(std::chrono::nanoseconds(Request.Timeout).count());
        CHECK(WaitUntil(
            [&]()
            {
                HttpHandle Handle = 0;
                HttpResponse Response;
                while (Client.Poll(Handle, Response))
                {
                    CHECK(Response.Error == HttpError::Timeout);
                    CHECK(Open.erase(Handle) == 1);
                }
                return Open.empty();
            }));
        CHECK(Test.Requests == HttpClient::MaxRunning + 1);
    }
}

// WinHTTP of Wine closes the connection only after the server has sent something
TEST_CASE("HTTP: a request that ends early closes its connection", "[NetCore][Http]")
{
    SilentServer Test;
    HttpRequest Request;
    Request.Url = Test.Server.Url(GENERATE("/", "/half"));
    SECTION("Timeout")
    {
        PlatformTime::ScopedVirtualClock Clock{0};
        HttpClient Client;
        Client.Send(Request);
        REQUIRE(WaitUntil([&]() { return Test.Requests == 1; }));
        Clock.Clock().Advance(std::chrono::nanoseconds(Request.Timeout).count());
        CHECK(WaitUntil([&]() { return Test.Closed == 1; }));
    }
    SECTION("Cancel")
    {
        HttpClient Client;
        const HttpHandle Handle = Client.Send(Request);
        REQUIRE(WaitUntil([&]() { return Test.Requests == 1; }));
        Client.Cancel(Handle);
        CHECK(WaitUntil([&]() { return Test.Closed == 1; }));
    }
    SECTION("The client is destroyed")
    {
        {
            HttpClient Client;
            Client.Send(Request);
            Client.Send(Request);
            REQUIRE(WaitUntil([&]() { return Test.Requests == 2; }));
        }
        CHECK(WaitUntil([&]() { return Test.Closed == 2; }));
    }
}

TEST_CASE("HTTP: many requests, each with its own answer", "[NetCore][Http]")
{
    HttpTestServer Server(
        [](HttpTestPeer& t_Peer)
        {
            const String Text = t_Peer.ReadRequest();
            const String Body = Text.substr(5, Text.find(' ', 5) - 5);
            t_Peer.Send("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: " + std::to_string(Body.size()) +
                        "\r\n\r\n" + Body);
            t_Peer.Finish();
        });
    REQUIRE(Server.IsOpen());
    HttpClient Client;
    std::map<HttpHandle, String> Expected;
    for (uint32 Index = 0; Index < 60; ++Index)
    {
        HttpRequest Request;
        Request.Timeout = std::chrono::seconds(60);
        Request.Url = Server.Url("/" + std::to_string(Index * 7919));
        Expected[Client.Send(Request)] = std::to_string(Index * 7919);
    }
    CHECK(Expected.size() == 60);
    CHECK(WaitUntil(
        [&]()
        {
            HttpHandle Handle = 0;
            HttpResponse Response;
            while (Client.Poll(Handle, Response))
            {
                INFO(Response.ErrorText);
                REQUIRE(Expected.contains(Handle));
                CHECK(Response.Body == BytesOf(Expected[Handle]));
                Expected.erase(Handle);
            }
            return Expected.empty();
        }));
}

TEST_CASE("HTTP: an answer that is there is not given after Cancel", "[NetCore][Http]")
{
    FixedServer Test("HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n");
    HttpClient Client;
    HttpRequest Request;
    Request.Url = Test.Server.Url("/");
    const HttpHandle First = Client.Send(Request);
    REQUIRE(WaitUntil([&]() { return Test.Server.ConnectionCount() == 1; }));
    // Time for the answer to arrive. Poll is not called
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    Client.Cancel(First);

    HttpRequest Bad;
    Client.Cancel(Client.Send(Bad));

    // The next answer is the one of the next request
    const HttpHandle Next = Client.Send(Request);
    const std::optional<HttpResponse> Response = WaitFor(Client, Next);
    REQUIRE(Response.has_value());
    CHECK(Response->Status == 200);
}

TEST_CASE("HTTP: no connection", "[NetCore][Http]")
{
    HttpClient Client;
    HttpRequest Request;
    SECTION("nobody listens")
    {
        uint16 Port = 0;
        {
            HttpTestServer Server([](HttpTestPeer&) {});
            REQUIRE(Server.IsOpen());
            Port = Server.Port();
        }
        Request.Url = "http://127.0.0.1:" + std::to_string(Port) + "/";
        CHECK(Ask(Client, Request).Error == HttpError::CannotConnect);
    }
    SECTION("https to a server with no TLS")
    {
        HttpTestServer Server(
            [](HttpTestPeer& t_Peer)
            {
                t_Peer.Send("HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\n\r\n");
                t_Peer.Finish();
            });
        REQUIRE(Server.IsOpen());
        Request.Url = "https://127.0.0.1:" + std::to_string(Server.Port()) + "/";
        CHECK(Ask(Client, Request).Error == HttpError::Failed);
    }
}

TEST_CASE("HTTP: a request that breaks a rule is not sent", "[NetCore][Http]")
{
    HttpTestServer Server([](HttpTestPeer& t_Peer) { t_Peer.WaitForClose(); });
    REQUIRE(Server.IsOpen());
    const String Port = std::to_string(Server.Port());
    const String Local = Server.Url("");
    HttpClient Client;
    HttpRequest Request;
    Request.Url = Server.Url("/");

    SECTION("URL")
    {
        const String Url = GENERATE_COPY(String(),
                                         String("/"),
                                         String("127.0.0.1"),
                                         String("ftp://127.0.0.1/"),
                                         String("file:///etc/passwd"),
                                         "://127.0.0.1:" + Port,
                                         String("http://"),
                                         String("http:///path"),
                                         "http://:" + Port + "/",
                                         // Only this machine may be asked with no encryption
                                         String("http://example.com/"),
                                         String("http://localhost.example.com/"),
                                         String("http://10.0.0.1/"),
                                         String("http://[2001:db8::1]/"),
                                         // Who is the host here?
                                         "http://user@127.0.0.1:" + Port + "/",
                                         "http://127.0.0.1:" + Port + "@example.com/",
                                         "http://127.0.0.1:" + Port + "\\@example.com/",
                                         "http://127.0.0.1:" + Port + ":80/",
                                         String("http://127.0.0.1:/"),
                                         String("http://127.0.0.1:0/"),
                                         String("http://127.0.0.1:65536/"),
                                         String("http://127.0.0.1:+80/"),
                                         String("http://127.0.0.1:8a/"),
                                         String("http://[::1/"),
                                         "http://[::1]x:" + Port + "/",
                                         "http://[127.0.0.1]:" + Port + "/",
                                         Local + String("/#part"),
                                         Local + String("/a b"),
                                         Local + String("/a\\b"),
                                         // Libraries do not agree on what to ask for here
                                         Local + String("/a/../b"),
                                         Local + String("/a/./b"),
                                         Local + String("/.."),
                                         Local + String("/a/."),
                                         Local + String("/a/%2e%2E/b"),
                                         Local + String("/a/.%2e?b"),
                                         Local + String("/a\r\nX-Bad: 1"),
                                         Local + String("/\xC3\xA4"),
                                         Local + String(StringView("/\0", 2)),
                                         Local + String("/" + String(9000, 'a')));
        INFO(Url);
        Request.Url = Url;
        CHECK(Ask(Client, Request).Error == HttpError::BadRequest);
    }
    SECTION("headers")
    {
        const HttpHeader Header = GENERATE(HttpHeader{"", "a"},
                                           HttpHeader{"A B", "a"},
                                           HttpHeader{"A:", "a"},
                                           HttpHeader{"A\r\nB", "a"},
                                           HttpHeader{"A", "a\r\nB: c"},
                                           HttpHeader{"A", "a\nB: c"},
                                           HttpHeader{"A", String("a\0b", 3)},
                                           HttpHeader{"A", "\xC3\xA4"},
                                           HttpHeader{"A", String(17 * 1024, 'a')},
                                           HttpHeader{"host", "example.com"},
                                           HttpHeader{"Content-Length", "3"},
                                           HttpHeader{"transfer-encoding", "chunked"});
        INFO(Header.Name);
        Request.Headers = {Header};
        CHECK(Ask(Client, Request).Error == HttpError::BadRequest);
    }
    SECTION("the rest")
    {
        switch (GENERATE(0, 1, 2, 3, 4))
        {
        case 0:
            Request.Body = {1};
            break;
        case 1:
            Request.Timeout = std::chrono::milliseconds(0);
            break;
        case 2:
            Request.Timeout = std::chrono::hours(2);
            break;
        case 3:
            Request.Headers.assign(65, {"A", "b"});
            break;
        default:
            Request.Method = static_cast<HttpMethod>(99);
            break;
        }
        CHECK(Ask(Client, Request).Error == HttpError::BadRequest);
    }
    CHECK(Server.ConnectionCount() == 0);
}

// CheckHttpCertificate.py starts a server with a certificate that nobody signed, and then runs this
TEST_CASE("HTTP: a bad certificate", "[.HttpCertificate]")
{
    const char* const Url = std::getenv("FLING_TEST_HTTPS_URL");
    REQUIRE(Url != nullptr);
    HttpClient Client;
    HttpRequest Request;
    Request.Method = HttpMethod::Post;
    Request.Url = Url;
    Request.Body = BytesOf("secret");
    const HttpResponse Response = Ask(Client, Request);
    INFO(Response.ErrorText);
    CHECK(Response.Error == HttpError::Certificate);
}
