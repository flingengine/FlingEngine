#if WITH_DEV_TOOLS
#include "../Common/TestScopes.h"
#include "DevTools/DevTools.h"
#include "Ecs/ModuleRegistration.h"
#include "Ecs/RegisterEngine.h"
#include "ExecMode.h"
#include "Game.h"
#include "Input/Input.h"
#include "Threading/Lane.h"
#include "World.h"

#include <atomic>
#include <catch2/catch_all.hpp>
#include <memory>

// A game registers its own dev tool, and the world makes it and calls it. No remote control here:
// the commands do not need it.

namespace
{
    using namespace Fling;

    /** What the tool saw. The game has it, because the world makes the tool. */
    struct Seen
    {
        int Made = 0;
        int Frames = 0;
        std::atomic<uint64> LastPlayTick{0};
        std::atomic<uint64> Entities{0};
    };

    class CounterDevTool final : public DevTool
    {
    public:
        explicit CounterDevTool(Seen& t_Seen) : m_Seen(t_Seen) { ++m_Seen.Made; }

        void Register(DevTools& t_Tools) override
        {
            t_Tools.Commands().Add({.Name = "addOne",
                                    .Description = "Make an entity",
                                    .Params = {},
                                    .Run = [&t_Tools](const Json&, const DevReply& t_Reply)
                                    {
                                        // From the function of a read, as a tool does that must look first
                                        t_Tools.RequestRead(
                                            [&t_Tools, t_Reply](const WorldView&)
                                            {
                                                t_Tools.RequestEdit(Json::Parse(R"({"op":"spawn","name":"One"})"),
                                                                    [t_Reply](const WorldEditResult& t_Result)
                                                                    {
                                                                        Json Out = Json::Object();
                                                                        Out.SetUInt64("tick", t_Result.Tick);
                                                                        t_Reply.Result(Out);
                                                                    });
                                            });
                                    }});
        }

        void OnFrame() override { ++m_Seen.Frames; }

        void OnTick(const WorldView& t_View) override
        {
            if (t_View.IsPlaying)
            {
                m_Seen.LastPlayTick = t_View.Tick;
                m_Seen.Entities = t_View.Storage.EntityCount();
            }
        }

    private:
        Seen& m_Seen;
    };

    class ToolGame final : public Game
    {
    public:
        void Init(EntityStorage&) override {}

        void Register(ModuleRegistration& t_Modules) override
        {
            RegisterEngine(t_Modules);
            t_Modules.DevTool([this]() { return std::make_unique<CounterDevTool>(What); });
        }

        void OnStartGame(EntityStorage&) override {}
        void OnStopGame(EntityStorage&) override {}
        void Shutdown(EntityStorage&) override {}

        Seen What;
    };
} // namespace

TEST_CASE("A game's own dev tool has commands, and sees the frames and the ticks", "[devtools][threads]")
{
    const ExecMode Mode = GENERATE(ExecMode::Direct, ExecMode::Inline, ExecMode::Threaded);
    CAPTURE(ExecModeName(Mode));
    const LaneCheck::Scope MainLane{Lane::Frame};
    const auto TheGame = std::make_shared<ToolGame>();
    World TheWorld{TheGame};
    TheWorld.SetExecMode(Mode);
    TheWorld.SetGameLaneDesc({.Pacing = GameLanePacing::Stepped});
    REQUIRE(TheWorld.Init());
    REQUIRE(TheGame->What.Made == 1);

    const auto RunTicks = [&](const int t_Ticks)
    {
        for (int i = 0; i < t_Ticks; ++i)
        {
            TheWorld.Update(1.0f / 30.0f);
            if (Mode == ExecMode::Threaded && TheWorld.IsPlaying())
            {
                TheWorld.StepGameLane(1);
            }
        }
    };
    TheWorld.RequestGameStart();
    RunTicks(3);
    REQUIRE(TheWorld.IsPlaying());
    REQUIRE(TheGame->What.Frames == 3);
    REQUIRE(TheGame->What.LastPlayTick == TheWorld.GetTickCount());

    // The engine's commands and the game's are in one list
    const DevCommands& Commands = TheWorld.GetDevTools().Commands();
    std::atomic<uint64> Tick{0};
    const auto Call = [&](const StringView t_Name)
    {
        Commands.Run(t_Name,
                     Json(),
                     DevReply([&](const bool t_Ok, DevError, String, const Json& t_Result)
                              { Tick = t_Ok ? t_Result.GetUInt64("tick") : 0; }));
    };
    Call("status");
    RunTicks(1);
    REQUIRE(Tick > 0);

    Tick = 0;
    Call("addOne");
    RunTicks(3);
    REQUIRE(Tick > 0);
    REQUIRE(TheGame->What.Entities == 1);
    TheWorld.Shutdown();
}

TEST_CASE("The press and mouse commands reach the game as input messages", "[devtools]")
{
    const TestScopes::InputScope InputReady;
    const auto TheGame = std::make_shared<ToolGame>();
    World TheWorld{TheGame};
    REQUIRE(TheWorld.Init());
    const DevCommands& Commands = TheWorld.GetDevTools().Commands();
    InputMessageProcessor Reader = Input::Get().CreateProcessor();

    bool bAnswered = false;
    String Error;
    const auto Call = [&](const StringView t_Name, const StringView t_Params)
    {
        bAnswered = false;
        Error.clear();
        Commands.Run(t_Name,
                     Json::Parse(t_Params),
                     DevReply(
                         [&](const bool t_Ok, DevError, const StringView t_Error, const Json&)
                         {
                             bAnswered = true;
                             Error = t_Ok ? String() : String(t_Error);
                         }));
    };
    const auto IsHeld = [&](const InputKey t_Key)
    {
        for (const auto& Entry : Reader.GetState().GetDevices())
        {
            if (Entry.second.GetKeyState(t_Key).IsHeld)
            {
                return true;
            }
        }
        return false;
    };
    const auto Frame = [&]()
    {
        Input::Get().Poll();
        TheWorld.Update(1.0f / 30.0f);
        Reader.ConsumeUntil();
    };

    Call("press", R"({"key":"W","ticks":3})");
    Frame();
    REQUIRE(IsHeld(Keys::W));
    Call("press", R"({"key":"W"})");
    REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("held already"));
    bAnswered = false;
    const uint64 First = TheWorld.GetTickCount();
    for (int i = 0; i < 20 && IsHeld(Keys::W); ++i)
    {
        Frame();
    }
    REQUIRE(bAnswered);
    REQUIRE(Error.empty());
    REQUIRE_FALSE(IsHeld(Keys::W));
    REQUIRE(TheWorld.GetTickCount() >= First + 3);

    Call("press", R"({"key":"NoSuchKey"})");
    REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("there is no key 'NoSuchKey'"));
    Call("press", R"({"key":"W","ticks":0})");
    REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("from 1 to"));
    Call("mouse", "{}");
    REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring("needs a"));
    Call("mouse", R"({"move":[30,-7]})");
    REQUIRE(Error.empty());
    Frame();
    bool bMoved = false;
    for (const auto& Entry : Reader.GetState().GetDevices())
    {
        bMoved = bMoved || (Entry.second.PointerX == 30.0f && Entry.second.PointerY == -7.0f);
    }
    REQUIRE(bMoved);
    TheWorld.Shutdown();
}
#endif // WITH_DEV_TOOLS
