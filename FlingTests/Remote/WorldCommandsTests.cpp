#include "Components/Name.hpp"
#include "Components/Transform.h"
#include "DevTools/DevTools.h"
#include "Ecs/ModuleRegistration.h"
#include "Ecs/RegisterEngine.h"
#include "ExecMode.h"
#include "Game.h"
#include "GameLane.h"
#include "Json.h"
#include "Logger.h"
#include "Misc/Process.h"
#include "PlatformTime.h"
#include "RemoteClient.h"
#include "RemoteProtocol.h"
#include "RemoteServer.h"
#include "RemoteSession.h"
#include "Threading/Lane.h"
#include "World.h"

#include <atomic>
#include <catch2/catch_all.hpp>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

// The world commands against a world that plays in each exec mode, with a client in the
// process and with the fling program.

namespace
{
    using namespace Fling;
    using Catch::Matchers::ContainsSubstring;

    struct Lamp
    {
        static constexpr ComponentInfo Component{.Name = "Lamp"};
        using Requires = TypeList<Transform>;

        float Power = 1.0f;
    };

    class RemoteTestGame final : public Game
    {
    public:
        void Init(EntityStorage& t_Storage) override
        {
            for (int i = 0; i < 3; ++i)
            {
                const Entity Each = t_Storage.Create(Transform{}, Lamp{});
                t_Storage.Add<NameComponent>(Each).Name = Name(i == 0 ? "First" : "Lamp");
            }
        }

        void Register(ModuleRegistration& t_Modules) override
        {
            RegisterEngine(t_Modules);
            t_Modules.Component<Lamp>([](TypeBuilder<Lamp>& t_Type)
                                      { t_Type.Field("power", &Lamp::Power).Range(0.0f, 10.0f); });
        }

        void OnStartGame(EntityStorage&) override {}
        void OnStopGame(EntityStorage&) override {}
        void Shutdown(EntityStorage&) override {}
    };

    /** A world on the real clock, with remote control. */
    class RemoteWorld
    {
    public:
        explicit RemoteWorld(const ExecMode t_Mode, const bool t_Play = true)
        {
            Logger::Get().Init();
            Logger::GetCurrentConsole()->set_level(spdlog::level::off);
            Logger::GetCurrentLogFile()->set_level(spdlog::level::off);
            m_Folder = PathToUtf8(std::filesystem::temp_directory_path() / "fling_remote_tests" /
                                  PathFromUtf8(RemoteSession::MakeToken()));
            TheWorld.SetExecMode(t_Mode);
            TheWorld.SetSystemRunnerConfig(SystemRunnerConfig{.SimHz = 120});
            TheWorld.SetTickClock([]() { return PlatformTime::NowNanoseconds(); });
            REQUIRE(TheWorld.Init());
            String Error;
            REQUIRE(Server.Start({.Port = 0, .SessionFolder = m_Folder}, Error));
            REQUIRE(RemoteSession::Load(Server.GetSessionPath(), Session, Error));
            if (t_Play)
            {
                TheWorld.RequestGameStart();
            }
            Frame();
            REQUIRE(TheWorld.IsPlaying() == t_Play);
            // The first tick adds LocalToWorld, so what the entities have does not depend on the speed of the computer
            while (t_Play && Call("status").Value.GetInt("tick") == 0)
            {
            }
        }

        ~RemoteWorld()
        {
            Server.Stop();
            TheWorld.Shutdown();
            std::error_code Ignored;
            std::filesystem::remove_all(PathFromUtf8(m_Folder), Ignored);
        }

        void Frame()
        {
            Server.Pump();
            TheWorld.Update(0.001f);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        /** Run t_Work on another thread while this one runs frames. */
        void WhilePlaying(const std::function<void()>& t_Work)
        {
            std::atomic<bool> bDone{false};
            std::thread Worker(
                [&]()
                {
                    t_Work();
                    bDone = true;
                });
            while (!bDone)
            {
                Frame();
            }
            Worker.join();
        }

        RemoteResult Call(const StringView t_Method, const char* t_Params = "{}")
        {
            RemoteResult Result;
            Json Params;
            REQUIRE(Json::TryParse(t_Params, Params, Result.Error));
            WhilePlaying(
                [&]()
                {
                    RemoteClient Client;
                    if (Client.Connect(Session, Result.Error))
                    {
                        Result = Client.Call(t_Method, Params);
                    }
                });
            INFO(t_Method << " " << t_Params << ": " << Result.Error);
            REQUIRE(Result.State != RemoteResult::Status::NoAnswer);
            return Result;
        }

        String ErrorOf(const StringView t_Method, const char* t_Params)
        {
            const RemoteResult Result = Call(t_Method, t_Params);
            REQUIRE_FALSE(Result.Ok());
            return Result.Error;
        }

        /** Run the fling program on this world. */
        ProcessResult Cli(std::vector<String> t_Arguments)
        {
            t_Arguments.insert(t_Arguments.begin(), {"--session", Server.GetSessionPath()});
            ProcessResult Result;
            WhilePlaying([&]() { Result = RunProcess(FLING_TEST_CLI, t_Arguments); });
            INFO(Result.Output);
            REQUIRE(Result.Started);
            return Result;
        }

        const LaneCheck::Scope MainLane{Lane::Frame};
        World TheWorld{std::make_shared<RemoteTestGame>()};
        RemoteServer Server{TheWorld.GetDevTools().Commands()};
        RemoteSession Session;

    private:
        String m_Folder;
    };

    Json Fields(const RemoteResult& t_Entity, const StringView t_Component)
    {
        return t_Entity.Value.Get("components").Get(t_Component);
    }
} // namespace

TEST_CASE("Remote world: spawn, read, move, set and destroy in each exec mode", "[remote][threads]")
{
    const ExecMode Mode = GENERATE(ExecMode::Direct, ExecMode::Inline, ExecMode::Threaded);
    CAPTURE(ExecModeName(Mode));
    RemoteWorld Remote(Mode);

    const RemoteResult Status = Remote.Call("status");
    REQUIRE(Status.Ok());
    REQUIRE(Status.Value.GetBool("playing"));
    REQUIRE(Status.Value.GetInt("entityCount") == 3);
    REQUIRE(Status.Value.GetInt("simHz") == 120);
    REQUIRE(Status.Value.GetString("exec") == ExecModeName(Mode));

    const RemoteResult Spawned =
        Remote.Call("spawn", R"({"name":"New","position":[1,2,3],"components":{"Lamp":{"power":4}}})");
    REQUIRE(Spawned.Ok());
    REQUIRE(Spawned.Value.GetInt("tick") > 0);
    const String Handle = Spawned.Value.GetString("entity");

    RemoteResult Got = Remote.Call("get", R"({"entity":"New"})");
    REQUIRE(Got.Value.GetString("entity") == Handle);
    // The read came after the tick of the edit, and the systems of that tick saw the entity
    REQUIRE(Got.Value.GetInt("tick") >= Spawned.Value.GetInt("tick"));
    REQUIRE(Got.Value.GetVec3("worldPosition") == glm::vec3(1, 2, 3));
    REQUIRE(Fields(Got, "Lamp").GetFloat("power") == 4.0f);
    REQUIRE(Fields(Got, "Transform").GetVec3("position") == glm::vec3(1, 2, 3));

    REQUIRE(Remote.Call("move", R"({"entity":"New","position":[5,0,0]})").Ok());
    REQUIRE(Remote.Call("set", R"({"entity":"New","field":"Lamp.power","value":7})").Ok());
    REQUIRE(Remote.Call("set", R"({"entity":"New","components":{"Transform":{"scale":[2,2,2]}}})").Ok());
    Got = Remote.Call("get", R"({"entity":"New"})");
    REQUIRE(Fields(Got, "Lamp").GetFloat("power") == 7.0f);
    REQUIRE(Fields(Got, "Transform").GetVec3("position") == glm::vec3(5, 0, 0));
    REQUIRE(Fields(Got, "Transform").GetVec3("scale") == glm::vec3(2, 2, 2));

    REQUIRE(Remote.Call("destroy", R"({"entity":"New"})").Ok());
    REQUIRE_THAT(Remote.ErrorOf("get", R"({"entity":"New"})"), ContainsSubstring("no entity 'New'"));
    REQUIRE(Remote.Call("status").Value.GetInt("entityCount") == 3);
}

TEST_CASE("Remote world: the entity list has filters and a limit", "[remote]")
{
    RemoteWorld Remote(ExecMode::Direct);
    RemoteResult List = Remote.Call("entities");
    REQUIRE(List.Value.GetInt("total") == 3);
    REQUIRE(List.Value.Get("entities").Size() == 3);
    REQUIRE(List.Value.Get("entities").At(0).GetString("name") == "First");
    // The name is the label of the entity, not one of its components
    REQUIRE(List.Value.Get("entities").At(0).Get("components").Dump(-1) == R"(["Lamp","LocalToWorld","Transform"])");
    REQUIRE(List.Value.Get("entities").At(0).Contains("transform"));

    List = Remote.Call("entities", R"({"name":"Lam","with":"Lamp,Transform","limit":1,"skip":1})");
    REQUIRE(List.Value.GetInt("total") == 2);
    REQUIRE(List.Value.Get("entities").Size() == 1);
    REQUIRE(Remote.Call("entities", R"({"with":"Children"})").Value.GetInt("total") == 0);
    REQUIRE(Remote.Call("entities", R"({"skip":99})").Value.Get("entities").Size() == 0);
    REQUIRE_THAT(Remote.ErrorOf("entities", R"({"with":"Lmap"})"), ContainsSubstring("no component type 'Lmap'"));

    REQUIRE_THAT(Remote.ErrorOf("entities", R"({"limit":201})"), ContainsSubstring("from 0 to 200"));

    // Only the components that the client asks for
    List = Remote.Call("entities", R"({"name":"First","only":"Lamp"})");
    REQUIRE(List.Value.Get("entities").At(0).Get("components").Dump(-1) == R"({"Lamp":{"power":1.0}})");
    REQUIRE_FALSE(List.Value.Get("entities").At(0).Contains("transform"));
    const RemoteResult One = Remote.Call("get", R"({"entity":"First","only":"Lamp"})");
    REQUIRE(One.Value.Get("components").Dump(-1) == R"({"Lamp":{"power":1.0}})");
    REQUIRE_THAT(Remote.ErrorOf("get", R"({"entity":"First","only":"Lmap"})"), ContainsSubstring("'Lmap'"));

    const RemoteResult Types = Remote.Call("types", R"({"type":"Lamp"})");
    const Json Power = Types.Value.Get("types").At(0).Get("fields").At(0);
    REQUIRE(Power.GetString("name") == "power");
    REQUIRE(Power.GetFloat("max") == 10.0f);
    REQUIRE_THAT(Remote.ErrorOf("types", R"({"type":"Lmap"})"), ContainsSubstring("no component type 'Lmap'"));
}

TEST_CASE("Remote world: an edit that is not valid changes nothing and says why", "[remote]")
{
    RemoteWorld Remote(ExecMode::Direct);
    REQUIRE_THAT(Remote.ErrorOf("set", R"({"entity":"First","field":"Lamp.power","value":11})"),
                 ContainsSubstring("Lamp.power must be a number from 0 to 10, not 11"));
    REQUIRE_THAT(Remote.ErrorOf("set", R"({"entity":"Lamp","field":"Lamp.power","value":1})"),
                 ContainsSubstring("2 entities have the name 'Lamp'"));
    REQUIRE_THAT(Remote.ErrorOf("set", R"({"entity":"First","field":"power","value":1})"),
                 ContainsSubstring("<component>.<field>"));
    REQUIRE_THAT(Remote.ErrorOf("set", R"({"entity":"First","field":"Lamp.power"})"), ContainsSubstring("\"value\""));
    REQUIRE_THAT(Remote.ErrorOf("move", R"({"entity":"First"})"), ContainsSubstring("needs a position"));
    REQUIRE_THAT(Remote.ErrorOf("spawn", R"({"components":{"Lamp":{"power":-1}}})"), ContainsSubstring("Lamp.power"));
    REQUIRE(Remote.Call("status").Value.GetInt("entityCount") == 3);
}

TEST_CASE("Remote world: reads work when no tick runs, and edits say that they cannot", "[remote][threads]")
{
    const ExecMode Mode = GENERATE(ExecMode::Direct, ExecMode::Threaded);
    CAPTURE(ExecModeName(Mode));
    const char* Move = R"({"entity":"First","position":[1,0,0]})";
    {
        RemoteWorld Remote(Mode, /* t_Play */ false);
        REQUIRE_FALSE(Remote.Call("status").Value.GetBool("playing"));
        const RemoteResult Result = Remote.Call("move", Move);
        REQUIRE(Result.Code == RemoteProtocol::NotPossible);
        REQUIRE_THAT(Result.Error, ContainsSubstring("not playing"));
    }
    RemoteWorld Remote(Mode);
    Remote.TheWorld.PauseTicks();
    // The pause runs at the next wake, so the first status can come before it
    RemoteResult Status = Remote.Call("status");
    Status = Remote.Call("status");
    REQUIRE(Status.Value.GetBool("paused"));
    REQUIRE_THAT(Remote.ErrorOf("move", Move), ContainsSubstring("paused"));
    Remote.TheWorld.ResumeTicks();
    Remote.Call("status");
    REQUIRE(Remote.Call("move", Move).Ok());
}

TEST_CASE("fling: the command line tool controls a game", "[remote][cli]")
{
    RemoteWorld Remote(ExecMode::Threaded);

    ProcessResult Result = Remote.Cli({"spawn", "New", "0,1.5,-2", "--components", R"({"Lamp":{"power":2}})"});
    REQUIRE(Result.ExitCode == 0);
    REQUIRE_THAT(Result.Output, ContainsSubstring("\"entity\":\"3:0\""));

    REQUIRE(Remote.Cli({"move", "New", "-4,5,6", "--scale=3,3,3"}).ExitCode == 0);
    REQUIRE(Remote.Cli({"set", "New", "Lamp.power", "8.5"}).ExitCode == 0);
    REQUIRE(Remote.Cli({"set", "3:0", "Parent.value", "First"}).ExitCode == 0);
    Result = Remote.Cli({"get", "New"});
    REQUIRE(Result.ExitCode == 0);
    REQUIRE_THAT(Result.Output, ContainsSubstring("\"power\":8.5"));
    REQUIRE_THAT(Result.Output, ContainsSubstring("\"position\":[-4.0,5.0,6.0]"));
    REQUIRE_THAT(Result.Output, ContainsSubstring("\"scale\":[3.0,3.0,3.0]"));
    REQUIRE_THAT(Result.Output, ContainsSubstring("\"Parent\":{\"value\":\"0:0\"}"));

    // The game says no: 1, and the reason
    Result = Remote.Cli({"set", "New", "Lamp.power", "bright"});
    REQUIRE(Result.ExitCode == 1);
    REQUIRE_THAT(Result.Output, ContainsSubstring("Lamp.power must be a number from 0 to 10, not \"bright\""));

    // The arguments are wrong: 3
    REQUIRE(Remote.Cli({"fly"}).ExitCode == 3);
    REQUIRE(Remote.Cli({"move", "New", "here"}).ExitCode == 3);
    REQUIRE(Remote.Cli({"get", "New", "Lamp", "Old"}).ExitCode == 3);
    REQUIRE(Remote.Cli({"get", "--wrong", "1"}).ExitCode == 3);
    REQUIRE(Remote.Cli({}).ExitCode == 3);

    Result = Remote.Cli({"help"});
    REQUIRE(Result.ExitCode == 0);
    REQUIRE_THAT(Result.Output, ContainsSubstring("set <entity> [field] [value]"));

    // No game answers: 2
    const ProcessResult Gone = RunProcess(FLING_TEST_CLI, {"--session", "no_such_file.json", "status"});
    REQUIRE(Gone.ExitCode == 2);
}
