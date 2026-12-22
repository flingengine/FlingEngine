#include "Components/EntityGuid.h"
#include "Components/Name.hpp"
#include "Components/Transform.h"
#include "Ecs/ModuleRegistration.h"
#include "Ecs/RegisterEngine.h"
#include "ExecMode.h"
#include "Game.h"
#include "GameLane.h"
#include "HierarchyUtil.h"
#include "Logger.h"
#include "PlatformTime.h"
#include "World.h"

#include <catch2/catch_all.hpp>
#include <memory>
#include <vector>

// What one play session leaves behind when it stops (Docs/threading-model.md section 5): the
// clock state of the session (a pause, clock commands) ends with it, so Edit and the next
// session tick again in every exec mode.

using namespace Fling;

namespace
{
    class EmptyGame final : public Game
    {
    public:
        void Init(EntityStorage&) override {}
        void Register(ModuleRegistration& t_Modules) override { RegisterEngine(t_Modules); }
        void OnStartGame(EntityStorage&) override {}
        void OnStopGame(EntityStorage&) override {}
        void Shutdown(EntityStorage&) override {}
    };

    /** A world on a virtual clock; in Threaded play the game thread runs one wake per Frame (Stepped pacing). */
    class SessionWorld
    {
    public:
        explicit SessionWorld(const ExecMode t_Mode)
        {
            Logger::Get().Init();
            Logger::GetCurrentConsole()->set_level(spdlog::level::off);
            Logger::GetCurrentLogFile()->set_level(spdlog::level::off);
            m_World = std::make_unique<World>(std::make_shared<EmptyGame>());
            m_World->SetExecMode(t_Mode);
            m_World->SetTickClock([]() { return PlatformTime::NowNanoseconds(); });
            m_World->SetTickTimelineStart(0);
            GameLaneDesc Desc;
            Desc.Pacing = GameLanePacing::Stepped;
            m_World->SetGameLaneDesc(Desc);
            REQUIRE(m_World->Init());
        }

        ~SessionWorld() { m_World->Shutdown(); }

        SessionWorld(const SessionWorld&) = delete;
        SessionWorld& operator=(const SessionWorld&) = delete;

        /** Move the clock on by t_Ticks tick lengths, then run one frame. */
        void Frame(const int64 t_Ticks = 1)
        {
            m_NowNs += t_Ticks * m_World->GetSystemRunnerConfig().FixedStep().count();
            m_Clock.Clock().Set(m_NowNs);
            if (m_World->GetGameLane() != nullptr)
            {
                m_World->StepGameLane(1);
            }
            m_World->Update(0.001f);
        }

        World& Get() { return *m_World; }

    private:
        PlatformTime::ScopedVirtualClock m_Clock{0};
        int64 m_NowNs = 0;
        std::unique_ptr<World> m_World;
    };
} // namespace

TEST_CASE("Play sessions: a stop while the ticks are paused leaves Edit and the next session ticking",
          "[world][play][threads]")
{
    // Mutation note: fails if StopGame keeps the runner's pause or the queued clock commands
    const ExecMode Mode = GENERATE(ExecMode::Direct, ExecMode::Inline, ExecMode::Threaded);
    INFO("exec mode " << ExecModeName(Mode));
    SessionWorld Rig(Mode);
    Rig.Get().RequestGameStart();
    Rig.Frame();
    REQUIRE(Rig.Get().IsPlaying());
    Rig.Frame(2);

    SECTION("The pause ran")
    {
        Rig.Get().PauseTicks();
        Rig.Frame();
        const uint64 Paused = Rig.Get().GetTickCount();
        Rig.Frame(2);
        REQUIRE(Rig.Get().GetTickCount() == Paused);
    }
    SECTION("The pause is still queued")
    {
        Rig.Get().PauseTicks();
    }

    Rig.Get().RequestGameStop();
    Rig.Frame(0);
    REQUIRE_FALSE(Rig.Get().IsPlaying());

    // Edit ticks run on this thread
    const uint64 Stopped = Rig.Get().GetTickCount();
    Rig.Frame(2);
    CHECK(Rig.Get().GetTickCount() > Stopped);

    // A new session ticks, also on a new game thread
    Rig.Get().RequestGameStart();
    Rig.Frame(0);
    REQUIRE(Rig.Get().IsPlaying());
    const uint64 Started = Rig.Get().GetTickCount();
    Rig.Frame(2);
    CHECK(Rig.Get().GetTickCount() > Started);
}

TEST_CASE("Play sessions: every session starts at tick 1, however long Edit ticked before it", "[world][play][threads]")
{
    // Mutation note: fails if World::StartGame does not call SystemRunner::RestartTicks (the
    // session's tick numbers and SimTime then depend on the time spent in Edit)
    const ExecMode Mode = GENERATE(ExecMode::Direct, ExecMode::Inline, ExecMode::Threaded);
    INFO("exec mode " << ExecModeName(Mode));

    const auto Session = [Mode](const int64 t_EditTicks)
    {
        SessionWorld Rig(Mode);
        Rig.Get().KeepTickRecords();
        Rig.Frame(t_EditTicks);
        (void)Rig.Get().TakeNewTickRecords();
        Rig.Get().RequestGameStart();
        Rig.Frame(0);
        REQUIRE(Rig.Get().IsPlaying());
        for (int i = 0; i < 6; ++i)
        {
            Rig.Frame();
        }
        std::vector<TickRecord> Records = Rig.Get().TakeNewTickRecords();
        // Stop and start again: the next session starts at tick 1 too
        Rig.Get().RequestGameStop();
        Rig.Frame(0);
        Rig.Frame(3);
        (void)Rig.Get().TakeNewTickRecords();
        Rig.Get().RequestGameStart();
        Rig.Frame(0);
        for (int i = 0; i < 6; ++i)
        {
            Rig.Frame();
        }
        const std::vector<TickRecord> Again = Rig.Get().TakeNewTickRecords();
        REQUIRE(Again.size() == Records.size());
        for (size_t i = 0; i < Records.size(); ++i)
        {
            CHECK(Again[i].Stamp.Tick == Records[i].Stamp.Tick);
            CHECK(Again[i].Stamp.ElapsedNs == Records[i].Stamp.ElapsedNs);
            CHECK(Again[i].Stamp.StateHash == Records[i].Stamp.StateHash);
        }
        return Records;
    };

    const std::vector<TickRecord> Short = Session(1);
    const std::vector<TickRecord> Long = Session(11);
    REQUIRE_FALSE(Short.empty());
    REQUIRE(Short.size() == Long.size());
    for (size_t i = 0; i < Short.size(); ++i)
    {
        INFO("play tick " << i + 1);
        CHECK(Short[i].Stamp.Tick == i + 1);
        CHECK(Long[i].Stamp.Tick == i + 1);
        CHECK(Short[i].Stamp.ElapsedNs == Long[i].Stamp.ElapsedNs);
        CHECK(Short[i].Stamp.StateHash == Long[i].Stamp.StateHash);
    }
}

TEST_CASE("Play sessions: every session gives the saved entities the same handles", "[world][play]")
{
    // Mutation note: fails if the stop puts the entities back in handles that depend on the last
    // session. Physics makes bodies in handle order and the state hash reads the handles, so
    // the same level then simulates differently in the next session.
    SessionWorld Rig(ExecMode::Direct);
    Rig.Get().KeepTickRecords();
    EntityStorage& Storage = Rig.Get().GetStorage();
    // As a level can leave them: names in no order, an entity with no name, types that differ,
    // a hole in the indices, values with no exact decimal, and a link to a later entity
    const Entity Hole = Storage.Create();
    std::vector<Entity> Made;
    for (const char* const Text : {"Zed", "Alpha", "", "Mid", "Beta"})
    {
        const Entity Each = Made.emplace_back(Storage.Create());
        if (*Text != '\0')
        {
            Storage.Add<NameComponent>(Each).Name = Name(Text);
        }
        if (Made.size() != 2)
        {
            Storage.Add<Transform>(Each).Position.x = 1.0f / static_cast<float>(2 + Made.size());
        }
    }
    HierarchyUtil::SetParent(Storage, Made[0], Made[4]);
    Storage.Destroy(Hole);
    std::vector<Entity> Order;
    Storage.EachEntity([&](const Entity Each) { Order.push_back(Each); });

    std::vector<std::vector<uint64>> Sessions;
    for (int Session = 0; Session < 3; ++Session)
    {
        (void)Rig.Get().TakeNewTickRecords();
        Rig.Get().RequestGameStart();
        Rig.Frame(0);
        // Play makes entities too, a different number each session
        for (int i = 0; i < Session; ++i)
        {
            const Entity Spawned = Storage.Create();
            Rig.Frame();
            Storage.Destroy(Spawned);
        }
        (void)Rig.Get().TakeNewTickRecords();
        Rig.Frame(3);
        std::vector<uint64>& Hashes = Sessions.emplace_back();
        for (const TickRecord& Record : Rig.Get().TakeNewTickRecords())
        {
            Hashes.push_back(Record.Stamp.StateHash);
        }
        Rig.Get().RequestGameStop();
        Rig.Frame(0);
        // The same entities, in the same order, with nothing added
        std::vector<Entity> Restored;
        Storage.EachEntity([&](const Entity Each) { Restored.push_back(Each); });
        CHECK(Restored == Order);
        CHECK_FALSE(Storage.Has<NameComponent>(Made[2]));
        CHECK_FALSE(Storage.Has<EntityGuid>(Made[0]));
        CHECK(Storage.Get<Parent>(Made[0]).Value == Made[4]);
    }
    REQUIRE_FALSE(Sessions[0].empty());
    CHECK(Sessions[1] == Sessions[0]);
    CHECK(Sessions[2] == Sessions[0]);
}

TEST_CASE("Play sessions: with several frames a tick, tick 1 runs on the first frame of play", "[world][play]")
{
    // Mutation note: fails if SystemRunner::RestartTicks keeps the frame count of Edit
    const int EditFrames = GENERATE(1, 2, 3, 4);
    INFO("Edit frames " << EditFrames);
    World Play(std::make_shared<EmptyGame>());
    SystemRunnerConfig Config;
    Config.OneTickPerFrame = true;
    Config.FramesPerTick = 3;
    Play.SetSystemRunnerConfig(Config);
    REQUIRE(Play.Init());
    for (int i = 0; i < EditFrames; ++i)
    {
        Play.Update(0.01f);
    }
    Play.RequestGameStart();
    for (const uint64 Want : {1, 1, 1, 2, 2, 2, 3})
    {
        Play.Update(0.01f);
        CHECK(Play.GetTickCount() == Want);
    }
    Play.Shutdown();
}
