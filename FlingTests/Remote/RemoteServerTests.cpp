#include "Json.h"
#include "Logger.h"
#include "Platform.h"
#include "RemoteClient.h"
#include "RemoteServer.h"
#include "RemoteSession.h"

#include <atomic>
#include <catch2/catch_all.hpp>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

// The server and its protocol, with commands of the test and no world.

namespace
{
    using namespace Fling;
    using Catch::Matchers::ContainsSubstring;

    /** A server with test commands, in a folder of its own. */
    class ServerFixture
    {
    public:
        ServerFixture()
        {
            Logger::Get().Init();
            Logger::GetCurrentConsole()->set_level(spdlog::level::off);
            m_Folder = PathToUtf8(std::filesystem::temp_directory_path() / "fling_remote_tests" /
                                  PathFromUtf8(RemoteSession::MakeToken()));
            Server.Commands().Add({.Name = "echo",
                                   .Description = "Answer with the params",
                                   .Params = {{.Name = "text", .Required = true, .Description = "any text"},
                                              {.Name = "count", .Kind = RemoteParamKind::Count, .Description = "n"},
                                              {.Name = "list", .Kind = RemoteParamKind::Numbers, .Description = "l"},
                                              {.Name = "data", .Kind = RemoteParamKind::Object, .Description = "o"}},
                                   .Run = [this](const Json& t_Params, const RemoteReply& t_Reply)
                                   {
                                       ++Calls;
                                       t_Reply.Result(t_Params);
                                       // The first answer counts
                                       t_Reply.Error(RemoteProtocol::InternalError, "a second answer");
                                   }});
            Server.Commands().Add({.Name = "drop",
                                   .Description = "Never answer",
                                   .Params = {},
                                   .Run = [](const Json&, const RemoteReply&) {
                                   }});
            Server.Commands().Add({.Name = "throw",
                                   .Description = "Fail",
                                   .Params = {},
                                   .Run = [](const Json&, const RemoteReply&)
                                   {
                                       throw std::runtime_error("oops");
                                   }});
            Server.Commands().Add({.Name = "keep",
                                   .Description = "Answer later",
                                   .Params = {},
                                   .Run = [this](const Json&, const RemoteReply& t_Reply)
                                   {
                                       Kept.push_back(t_Reply);
                                   }});
            String Error;
            const bool bStarted = Server.Start({.Port = 0, .SessionFolder = m_Folder}, Error);
            INFO(Error);
            REQUIRE(bStarted);
            REQUIRE(RemoteSession::Load(Server.GetSessionPath(), Session, Error));
        }

        ~ServerFixture()
        {
            Server.Stop();
            std::error_code Ignored;
            std::filesystem::remove_all(PathFromUtf8(m_Folder), Ignored);
        }

        /** Run client code on another thread while this one pumps, as the frame loop does. */
        void WhilePumping(const std::function<void()>& t_Client)
        {
            std::atomic<bool> bDone{false};
            std::thread ClientThread(
                [&]()
                {
                    t_Client();
                    bDone = true;
                });
            while (!bDone)
            {
                Server.Pump();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            ClientThread.join();
        }

        RemoteResult Call(const StringView t_Method, const Json& t_Params = Json::Object())
        {
            RemoteResult Result;
            WhilePumping(
                [&]()
                {
                    RemoteClient Client;
                    if (Client.Connect(Session, Result.Error))
                    {
                        Result = Client.Call(t_Method, t_Params);
                    }
                });
            return Result;
        }

        /** Send raw text on a new connection, and read what comes until the server closes it. */
        String SendRaw(const StringView t_Text)
        {
            String Answer;
            String Error;
            RemoteClient Client;
            REQUIRE(Client.Open(Session.Port, Error));
            Client.SetTimeout(std::chrono::seconds(5));
            REQUIRE(Client.Send(t_Text));
            String Line;
            while (Client.ReadLine(Line))
            {
                Answer += Line + "\n";
            }
            return Answer;
        }

        RemoteServer Server;
        RemoteSession Session;
        int Calls = 0;
        std::vector<RemoteReply> Kept;

    private:
        String m_Folder;
    };

    Json Parse(const StringView t_Text)
    {
        Json Out;
        String Error;
        REQUIRE(Json::TryParse(t_Text, Out, Error));
        return Out;
    }
} // namespace

TEST_CASE("Remote server: a client with the token calls a command", "[remote]")
{
    ServerFixture Fixture;
    const RemoteResult Result = Fixture.Call("echo", Parse(R"({"text":"hello","count":3,"list":[1,2.5]})"));
    REQUIRE(Result.Ok());
    REQUIRE(Result.Value.GetString("text") == "hello");
    REQUIRE(Result.Value.GetInt("count") == 3);

    const RemoteResult List = Fixture.Call("commands");
    REQUIRE(List.Ok());
    REQUIRE(List.Value.Get("commands").Size() == 5);
    const Json Echo = List.Value.Get("commands").At(1);
    REQUIRE(Echo.GetString("name") == "echo");
    REQUIRE(Echo.Get("params").At(1).GetString("kind") == "count");
}

TEST_CASE("Remote server: nothing runs without the token", "[remote]")
{
    ServerFixture Fixture;
    const String Echo = R"({"jsonrpc":"2.0","id":2,"method":"echo","params":{"text":"x"}})"
                        "\n";

    // No hello, a wrong token, and a web page that sends HTTP: one error, then the end. A command
    // that comes after it in the same packet does not run either
    REQUIRE_THAT(Fixture.SendRaw(Echo + Echo), ContainsSubstring("-32001"));
    REQUIRE_THAT(Fixture.SendRaw(R"({"jsonrpc":"2.0","id":1,"method":"hello","params":{"token":"0"}})"
                                 "\n" +
                                 Echo),
                 ContainsSubstring("the token is not the one"));
    REQUIRE_THAT(Fixture.SendRaw("POST / HTTP/1.1\r\nHost: localhost\r\n\r\n" + Echo), ContainsSubstring("-32700"));
    REQUIRE_THAT(Fixture.SendRaw(String(RemoteProtocol::MaxHelloBytes + 1, 'x')), ContainsSubstring("longer than"));
    Fixture.Server.Pump();
    REQUIRE(Fixture.Calls == 0);

    RemoteSession Wrong = Fixture.Session;
    Wrong.Token.back() = Wrong.Token.back() == '0' ? '1' : '0';
    RemoteClient Client;
    String Error;
    REQUIRE_FALSE(Client.Connect(Wrong, Error));
    REQUIRE_THAT(Error, ContainsSubstring("token"));
}

TEST_CASE("Remote server: the errors name what is wrong", "[remote]")
{
    ServerFixture Fixture;
    const auto Expect = [&](const StringView t_Method, const char* t_Params, const int32 t_Code, const char* t_Text)
    {
        INFO(t_Method << " " << t_Params);
        const RemoteResult Result = Fixture.Call(t_Method, Parse(t_Params));
        REQUIRE(Result.State == RemoteResult::Status::Refused);
        REQUIRE(Result.Code == t_Code);
        REQUIRE_THAT(Result.Error, ContainsSubstring(t_Text));
    };
    Expect("nothing", "{}", RemoteProtocol::MethodNotFound, "no command \"nothing\"");
    Expect("echo", "[1]", RemoteProtocol::InvalidParams, "must be an object");
    Expect("echo", "{}", RemoteProtocol::InvalidParams, "echo needs \"text\"");
    Expect("echo", R"({"text":1})", RemoteProtocol::InvalidParams, "\"text\" must be text, not 1");
    Expect("echo", R"({"text":"a","count":-1})", RemoteProtocol::InvalidParams, "a whole number, 0 or more, not -1");
    Expect("echo", R"({"text":"a","count":1.5})", RemoteProtocol::InvalidParams, "a whole number");
    Expect("echo", R"({"text":"a","list":[1,"b"]})", RemoteProtocol::InvalidParams, "a list of numbers");
    Expect("echo", R"({"text":"a","data":[]})", RemoteProtocol::InvalidParams, "an object");
    Expect("echo", R"({"text":"a","txet":1})", RemoteProtocol::InvalidParams, "It has: text, count, list, data");
    Expect("throw", "{}", RemoteProtocol::InternalError, "oops");
    Expect("drop", "{}", RemoteProtocol::NotPossible, "dropped");
    REQUIRE(Fixture.Calls == 0);
}

TEST_CASE("Remote server: text that is not UTF-8 is an error for the client, not the end of the game", "[remote]")
{
    ServerFixture Fixture;
    REQUIRE_THAT(Fixture.SendRaw("\xff\n"), ContainsSubstring("-32700"));
    REQUIRE_THAT(Fixture.SendRaw("{\"id\":\"\xc3\"}\n"), ContainsSubstring("-32700"));
    // An empty line is not hello
    REQUIRE_THAT(Fixture.SendRaw("\n\n"), ContainsSubstring("-32700"));

    std::vector<String> Lines;
    Fixture.WhilePumping(
        [&]()
        {
            RemoteClient Client;
            String Error;
            String Line;
            if (Client.Connect(Fixture.Session, Error) && Client.Send("\xff\n\n{\"\xfe\n") && Client.ReadLine(Line))
            {
                Lines.push_back(Line);
                if (Client.ReadLine(Line))
                {
                    Lines.push_back(Line);
                }
                if (Client.Call("echo", Parse(R"({"text":"x"})")).Ok())
                {
                    Lines.push_back("still here");
                }
            }
        });
    REQUIRE(Lines.size() == 3);
    REQUIRE_THAT(Lines[1], ContainsSubstring("-32700"));

    // A value of the game that is not UTF-8 is sent with a mark in its place
    Fixture.Kept.clear();
    RemoteResult Result;
    std::thread ClientThread(
        [&]()
        {
            RemoteClient Client;
            if (Client.Connect(Fixture.Session, Result.Error))
            {
                Result = Client.Call("keep", Json::Object());
            }
        });
    while (Fixture.Kept.empty())
    {
        Fixture.Server.Pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Json Bad = Json::Object();
    Bad.Set("name", "a\xff");
    Fixture.Kept.front().Result(Bad);
    ClientThread.join();
    REQUIRE(Result.Ok());
    REQUIRE(Result.Value.GetString("name") == "a\xef\xbf\xbd");
}

TEST_CASE("Remote server: a long value in an error is cut", "[remote]")
{
    ServerFixture Fixture;
    Json Params = Json::Object();
    Params.Set("text", "a");
    Params.Set("count", String(30000, 'x'));
    const RemoteResult Result = Fixture.Call("echo", Params);
    REQUIRE(Result.State == RemoteResult::Status::Refused);
    REQUIRE_THAT(Result.Error, ContainsSubstring("xxx..."));
    REQUIRE(Result.Error.size() < 300);

    // Never in the middle of a letter
    REQUIRE(Json::Text("\xc3\xa9\xc3\xa9\xc3\xa9").DumpShort(4) == "\"\xc3\xa9...");
}

TEST_CASE("Remote server: a client that sends without a stop gets every answer, and others get theirs", "[remote]")
{
    ServerFixture Fixture;
    constexpr int Count = 2000;
    int Answers = 0;
    bool bOther = false;
    Fixture.WhilePumping(
        [&]()
        {
            RemoteClient Client;
            RemoteClient Other;
            String Error;
            if (!Client.Connect(Fixture.Session, Error) || !Other.Connect(Fixture.Session, Error))
            {
                return;
            }
            String Text;
            for (int i = 0; i < Count; ++i)
            {
                Text += R"({"jsonrpc":"2.0","id":1,"method":"echo","params":{"text":"x"}})"
                        "\n";
            }
            Client.Send(Text);
            bOther = Other.Call("echo", Parse(R"({"text":"other"})")).Ok();
            String Line;
            while (Answers < Count && Client.ReadLine(Line))
            {
                ++Answers;
            }
        });
    REQUIRE(bOther);
    REQUIRE(Answers == Count);
    REQUIRE(Fixture.Calls == Count + 1);
}

TEST_CASE("Remote server: a client that does not read its answers waits, and the server stops", "[remote]")
{
    ServerFixture Fixture;
    RemoteClient Silent;
    String Error;
    REQUIRE(Silent.Connect(Fixture.Session, Error));
    // Each answer is as long as its request, so what the server keeps would grow with no end
    const String Request =
        R"({"jsonrpc":"2.0","id":1,"method":"echo","params":{"text":")" + String(60000, 'x') + "\"}}\n";
    Silent.SetTimeout(std::chrono::milliseconds(300));
    std::atomic<bool> bDone{false};
    std::thread Sender(
        [&]()
        {
            while (Silent.Send(Request))
            {
            }
            bDone = true;
        });
    while (!bDone)
    {
        Fixture.Server.Pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Sender.join();
    REQUIRE(Fixture.Call("echo", Parse(R"({"text":"other"})")).Ok());

    // Stop does not wait for it, and also not for one that still sends
    std::atomic<bool> bStop{false};
    std::thread Flood(
        [&]()
        {
            String Ignored;
            RemoteClient Client;
            if (Client.Connect(Fixture.Session, Ignored))
            {
                while (!bStop && Client.Send("{}\n"))
                {
                }
            }
        });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const auto Start = std::chrono::steady_clock::now();
    Fixture.Server.Stop();
    REQUIRE(std::chrono::steady_clock::now() - Start < std::chrono::seconds(3));
    bStop = true;
    Flood.join();
}

TEST_CASE("Remote server: connections with no hello do not keep a tool out", "[remote]")
{
    ServerFixture Fixture;
    std::vector<std::unique_ptr<RemoteClient>> Strangers;
    String Error;
    for (int i = 0; i < 40; ++i)
    {
        Strangers.push_back(std::make_unique<RemoteClient>());
        REQUIRE(Strangers.back()->Open(Fixture.Session.Port, Error));
    }
    REQUIRE(Fixture.Call("echo", Parse(R"({"text":"x"})")).Ok());

    // The tools have a limit of their own, and the one too many hears why
    std::vector<std::unique_ptr<RemoteClient>> Tools;
    for (int i = 0; i < 16; ++i)
    {
        Tools.push_back(std::make_unique<RemoteClient>());
        // The place of a client that closed a moment ago can be taken still
        REQUIRE(Tools.back()->Connect(Fixture.Session, Error));
    }
    RemoteClient Last;
    REQUIRE_FALSE(Last.Connect(Fixture.Session, Error));
    REQUIRE_THAT(Error, ContainsSubstring("16 clients already"));
}

TEST_CASE("Remote server: slow commands are spread over the frames", "[remote]")
{
    ServerFixture Fixture;
    RemoteServer Server;
    int Runs = 0;
    Server.Commands().Add({.Name = "slow",
                           .Description = "Take more than the time of a frame",
                           .Params = {},
                           .Run = [&](const Json&, const RemoteReply&)
                           {
                               ++Runs;
                               std::this_thread::sleep_for(std::chrono::milliseconds(2));
                           }});
    String Error;
    REQUIRE(Server.Start(
        {.Port = 0, .SessionFolder = PathToUtf8(PathFromUtf8(Fixture.Server.GetSessionPath()).parent_path())}, Error));
    RemoteSession Session;
    REQUIRE(RemoteSession::Load(Server.GetSessionPath(), Session, Error));
    RemoteClient Client;
    REQUIRE(Client.Connect(Session, Error));
    const String One = "{\"jsonrpc\":\"2.0\",\"method\":\"slow\"}\n";
    // The error answers after the three requests, so they wait for the main thread when it is here
    REQUIRE(Client.Send(One + One + One + "x\n"));
    String Line;
    REQUIRE(Client.ReadLine(Line));
    for (int i = 1; i <= 3; ++i)
    {
        Server.Pump();
        REQUIRE(Runs == i);
    }
}

TEST_CASE("Remote server: a bad line after hello does not end the connection", "[remote]")
{
    ServerFixture Fixture;
    std::vector<String> Lines;
    Fixture.WhilePumping(
        [&]()
        {
            RemoteClient Client;
            String Error;
            if (!Client.Connect(Fixture.Session, Error))
            {
                return;
            }
            Client.Send("not json\n");
            Client.Send("{\"jsonrpc\":\"2.0\",\"id\":7}\n");
            Client.Send(String(200, '[') + "\n");
            // A notification: no answer. Then a request in two parts
            Client.Send(R"({"jsonrpc":"2.0","method":"echo","params":{"text":"quiet"}})"
                        "\n");
            Client.Send(R"({"jsonrpc":"2.0","id":"last",)");
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            Client.Send(R"("method":"echo","params":{"text":"x"}})"
                        "\n");
            String Line;
            while (Lines.size() < 4 && Client.ReadLine(Line))
            {
                Lines.push_back(Line);
            }
        });
    REQUIRE(Lines.size() == 4);
    REQUIRE_THAT(Lines[0], ContainsSubstring("-32700"));
    REQUIRE_THAT(Lines[1], ContainsSubstring("-32600") && ContainsSubstring("\"id\":7"));
    REQUIRE_THAT(Lines[2], ContainsSubstring("nests too deep"));
    REQUIRE_THAT(Lines[3], ContainsSubstring("\"id\":\"last\"") && ContainsSubstring("result"));
    REQUIRE(Fixture.Calls == 2);
}

TEST_CASE("Remote server: an answer can come later, from another thread, or after Stop", "[remote]")
{
    ServerFixture Fixture;
    RemoteResult Result;
    std::thread ClientThread(
        [&]()
        {
            RemoteClient Client;
            if (Client.Connect(Fixture.Session, Result.Error))
            {
                Result = Client.Call("keep", Json::Object());
            }
        });
    while (Fixture.Kept.empty())
    {
        Fixture.Server.Pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::thread([&]() { Fixture.Kept.front().Result(Parse(R"({"late":true})")); }).join();
    ClientThread.join();
    REQUIRE(Result.Ok());
    REQUIRE(Result.Value.GetBool("late"));

    // The next one is still open when the server stops: its client sees the end, and the answer goes nowhere
    Fixture.Kept.clear();
    std::thread Second(
        [&]()
        {
            RemoteClient Client;
            if (Client.Connect(Fixture.Session, Result.Error))
            {
                Result = Client.Call("keep", Json::Object());
            }
        });
    while (Fixture.Kept.empty())
    {
        Fixture.Server.Pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Fixture.Server.Stop();
    Second.join();
    REQUIRE(Result.State == RemoteResult::Status::NoAnswer);
    REQUIRE_THAT(Result.Error, ContainsSubstring("closed the connection"));
    Fixture.Kept.front().Result(Json::Object());
}

TEST_CASE("Remote session: the file holds the secret, for this user, for this run", "[remote]")
{
    ServerFixture Fixture;
    const String Path = Fixture.Server.GetSessionPath();
    REQUIRE(Fixture.Session.Port == Fixture.Server.GetPort());
    REQUIRE(Fixture.Session.Token.size() == 32);
    REQUIRE(RemoteSession::MakeToken() != RemoteSession::MakeToken());
#if !FLING_WINDOWS
    const std::filesystem::perms Rights = std::filesystem::status(PathFromUtf8(Path)).permissions();
    REQUIRE((Rights & (std::filesystem::perms::group_all | std::filesystem::perms::others_all)) ==
            std::filesystem::perms::none);
#endif

    // The port is taken, so a second server on it does not start
    RemoteServer Second;
    String Error;
    REQUIRE_FALSE(Second.Start({.Port = Fixture.Session.Port, .SessionFolder = {}}, Error));
    REQUIRE_THAT(Error, ContainsSubstring("cannot listen on 127.0.0.1"));

    Fixture.Server.Stop();
    REQUIRE_FALSE(std::filesystem::exists(PathFromUtf8(Path)));
    RemoteSession Gone;
    REQUIRE_FALSE(RemoteSession::Load(Path, Gone, Error));
    RemoteClient Client;
    REQUIRE_FALSE(Client.Connect(Fixture.Session, Error));
}
