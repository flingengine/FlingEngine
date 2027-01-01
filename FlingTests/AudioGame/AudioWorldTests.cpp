#include "../Common/AudioTestUtil.h"
#include "AudioComponents.h"
#include "AudioScene.h"
#include "Components/CameraView.h"
#include "Ecs/ModuleRegistration.h"
#include "Ecs/RegisterEngine.h"
#include "Ecs/SystemRunner.h"
#include "ExecMode.h"
#include "Game.h"
#include "GameLane.h"
#include "PlatformTime.h"
#include "RegisterAudioGame.h"
#include "ResourceManager.h"
#include "SimMath.h"
#include "SimRate.h"
#include "Systems/SendAudioCuesSystem.h"
#include "World.h"

#include <catch2/catch_all.hpp>
#include <functional>
#include <utility>

// The audio of a whole world, in each exec mode: what a tick asks for is what the mixer plays.

using namespace AudioTest;

namespace
{
    constexpr const char* Pip = "Test/WorldPip"; // 0.001 in one sample: the sum of the output counts the pips
    constexpr const char* Drone = "Test/WorldDrone";

    /** What a tick of the test does. A system has no state, so it is here. Set before play, or between two steps. */
    struct TickState
    {
        AudioPause& Pause;
        AudioVolume& Volume;
        BackgroundMusic& Music;
        MusicOverlay& Overlay;
        std::function<void(AudioCue)> Cue;
    };
    std::function<void(uint64, TickState&)>& TickScript()
    {
        static std::function<void(uint64, TickState&)> s_Script;
        return s_Script;
    }

    class ScriptSystem final : public System<ScriptSystem,
                                             Access<Read<SimTime>,
                                                    Write<AudioPause>,
                                                    Write<AudioVolume>,
                                                    Write<BackgroundMusic>,
                                                    Write<MusicOverlay>,
                                                    Append<AudioCues>>>
    {
    public:
        static constexpr SystemInfo Info{.Name = "AudioTest.Script", .In = Order::Simulation};

        void FixedUpdate(Context& ctx) const
        {
            TickState State{.Pause = ctx.Singleton<AudioPause>(),
                            .Volume = ctx.Singleton<AudioVolume>(),
                            .Music = ctx.Singleton<BackgroundMusic>(),
                            .Overlay = ctx.Singleton<MusicOverlay>(),
                            .Cue = [&ctx](AudioCue t_Cue)
                            {
                                ctx.Queue<AudioCues>().Push(std::move(t_Cue));
                            }};
            if (TickScript())
            {
                TickScript()(ctx.Singleton<const SimTime>().Tick, State);
            }
        }
    };

    class AudioGame final : public Game
    {
    public:
        void Init(EntityStorage&) override {}
        void Register(ModuleRegistration& t_Modules) override
        {
            RegisterEngine(t_Modules);
            RegisterAudioGame(t_Modules);
            t_Modules.System<ScriptSystem>();
        }
        void OnStartGame(EntityStorage&) override {}
        void OnStopGame(EntityStorage&) override {}
        void Shutdown(EntityStorage&) override {}
    };

    class WorldRig
    {
    public:
        explicit WorldRig(const ExecMode t_Mode) : m_World(std::make_shared<World>(std::make_shared<AudioGame>()))
        {
            const AudioFormat Mono{.SampleRate = Rate, .Channels = 1};
            ResourceManager::LoadResource<AudioClip>(AssetPath(Pip), Mono, std::vector<float>{0.001f});
            ResourceManager::LoadResource<AudioClip>(AssetPath(Drone), Mono, std::vector<float>(Rate, 0.1f));

            m_World->SetExecMode(t_Mode);
            m_World->SetTickClock([]() { return PlatformTime::NowNanoseconds(); });
            m_World->SetTickTimelineStart(0);
            m_World->SetGameLaneDesc(GameLaneDesc{.Pacing = GameLanePacing::Stepped});
            REQUIRE(m_World->Init());
            Engine.Start(AudioEngineDesc{.Threaded = false, .SampleRate = Rate});
            Scene = std::make_unique<AudioScene>(Engine, m_World->GetStorage().Singleton<AudioCueLink>().Channel);
        }

        ~WorldRig()
        {
            m_World->Shutdown();
            TickScript() = nullptr;
        }

        WorldRig(const WorldRig&) = delete;
        WorldRig& operator=(const WorldRig&) = delete;

        void Play()
        {
            m_World->RequestGameStart();
            Frame();
            REQUIRE(m_World->IsPlaying());
        }

        void Stop()
        {
            m_World->RequestGameStop();
            Frame();
            REQUIRE_FALSE(m_World->IsPlaying());
        }

        /** Run ticks. In Threaded play no frame sees them until the next Frame. */
        void Ticks(const int t_Count)
        {
            for (int i = 0; i < t_Count; ++i)
            {
                m_Clock.Clock().Set(m_Clock.Clock().Now() + SimRate::StepNs(SimRate::DefaultHz));
                if (m_World->GetGameLane() != nullptr)
                {
                    m_World->StepGameLane(1);
                }
                else
                {
                    Frame();
                }
            }
        }

        /** One frame of the engine. Gives the last sample of the left channel. */
        float Frame()
        {
            m_World->Update(0.001f);
            Scene->Update(Shown().Singleton<AudioSnapshot>(), ListenerPose{});
            std::vector<float> Out(size_t{Rate} / 50 * 2);
            Engine.RenderOffline(Out);
            for (size_t i = 0; i < Out.size(); i += 2)
            {
                m_Sum += Out[i];
            }
            return Out[Out.size() - 2];
        }

        /** The pips that were heard since the last call. */
        int Pips() { return static_cast<int>(std::lround(std::exchange(m_Sum, 0.0) * 1000.0)); }

        EntityStorage& Storage() { return m_World->GetStorage(); }
        EntityStorage& Shown() { return m_World->GetPresentedStorage(); }
        World& GetWorld() { return *m_World; }

        AudioEngine Engine;
        std::unique_ptr<AudioScene> Scene;

    private:
        PlatformTime::ScopedVirtualClock m_Clock{0};
        std::shared_ptr<World> m_World;
        double m_Sum = 0.0;
    };

    AudioCue MakePip()
    {
        return AudioCue{.Clip = Pip};
    }
} // namespace

TEST_CASE("Audio world: each cue plays one time, in each play session", "[audio][world]")
{
    const ExecMode Mode = GENERATE(ExecMode::Direct, ExecMode::Inline, ExecMode::Threaded);
    CAPTURE(ExecModeName(Mode));
    WorldRig Rig(Mode);
    TickScript() = [](const uint64 t_Tick, TickState& t_State)
    {
        // From the first tick. Tick 2 has three
        for (uint64 i = 0; i < (t_Tick == 2 ? 3u : 1u); ++i)
        {
            t_State.Cue(MakePip());
        }
    };

    for (int Session = 0; Session < 3; ++Session)
    {
        CAPTURE(Session);
        Rig.Play();
        // In Threaded play the frame side skips nine of these ten ticks
        Rig.Ticks(10);
        Rig.Frame();
        REQUIRE(Rig.Pips() == 12);
        Rig.Frame();
        REQUIRE(Rig.Pips() == 0);
        Rig.Ticks(1);
        Rig.Frame();
        REQUIRE(Rig.Pips() == 1);

        // A cue that no frame showed before the stop is not heard in Edit or in the next session
        if (Mode == ExecMode::Threaded)
        {
            Rig.Ticks(1);
        }
        Rig.Stop();
        Rig.Frame();
        REQUIRE(Rig.Pips() == 0);
    }
}

TEST_CASE("Audio world: a tick that runs again does not send its cues again", "[audio][world]")
{
    SystemRegistry Systems;
    Systems.Add<ScriptSystem>();
    Systems.Add<SendAudioCuesSystem>();
    ScheduleResult Schedule = Systems.BuildSchedule();
    REQUIRE(Schedule.ErrorReport() == "");
    EntityStorage Storage;
    SystemRunner Runner(Systems, std::move(Schedule.Value), Storage);
    Runner.Create();
    Runner.PlayBegin(WorldRole::Play);
    TickScript() = [](uint64, TickState& t_State)
    {
        t_State.Cue(MakePip());
    };

    AudioCueChannel& Channel = *Storage.Singleton<AudioCueLink>().Channel;
    std::vector<uint64> Sent;
    const auto Run = [&](const int t_Ticks)
    {
        for (int i = 0; i < t_Ticks; ++i)
        {
            Runner.RunTick(WorldRole::Play);
        }
        Sent.clear();
        Channel.Cues.Drain([&Sent](const StampedCue& t_Cue) { Sent.push_back(t_Cue.Tick); });
        REQUIRE(Storage.Singleton<AudioCues>().Requests.empty());
    };
    Run(3);
    REQUIRE(Sent == std::vector<uint64>{1, 2, 3});

    // As a resimulation of the ticks 1 to 3, then a new one
    Runner.RestartTicks(0);
    Run(4);
    REQUIRE(Sent == std::vector<uint64>{4});

    // Another session starts at tick 1, and that is no repeat
    Runner.PlayEnd(WorldRole::Play);
    Runner.RestartTicks(0);
    Runner.PlayBegin(WorldRole::Play);
    Run(2);
    REQUIRE(Sent == std::vector<uint64>{1, 2});
    Runner.PlayEnd(WorldRole::Play);
    Runner.Destroy();
    TickScript() = nullptr;
}

TEST_CASE("Audio world: music, pauses and volumes reach the mixer, and end with the session", "[audio][world]")
{
    const ExecMode Mode = GENERATE(ExecMode::Direct, ExecMode::Inline, ExecMode::Threaded);
    CAPTURE(ExecModeName(Mode));
    WorldRig Rig(Mode);
    TickScript() = [](const uint64 t_Tick, TickState& t_State)
    {
        t_State.Music = {.Clip = Drone, .FadeSeconds = 0.0f};
        t_State.Volume.Music = t_Tick < 3 ? 1.0f : 0.5f;
        t_State.Pause.Music = t_Tick >= 5;
    };
    Rig.Play();
    Rig.Ticks(2);
    Rig.Frame();
    REQUIRE(Rig.Frame() == Catch::Approx(0.1f));
    Rig.Ticks(2);
    Rig.Frame();
    REQUIRE(Rig.Frame() == Catch::Approx(0.05f));
    Rig.Ticks(1);
    Rig.Frame();
    REQUIRE(Rig.Frame() == 0.0f);

    Rig.Stop();
    TickScript() = nullptr;
    REQUIRE_FALSE(Rig.Storage().Singleton<AudioPause>().Music);
    REQUIRE(Rig.Storage().Singleton<AudioVolume>().Music == 1.0f);
    // The play snapshot has the music from before play: none
    REQUIRE(Rig.Storage().Singleton<BackgroundMusic>().Clip.empty());
}

TEST_CASE("Audio world: the snapshot has the emitters and the ears in world space", "[audio][world]")
{
    const ExecMode Mode = GENERATE(ExecMode::Direct, ExecMode::Inline, ExecMode::Threaded);
    CAPTURE(ExecModeName(Mode));
    WorldRig Rig(Mode);
    const Entity Root = Rig.Storage().Create(Transform{.Position = glm::vec3(1.0f, 2.0f, 3.0f)});
    const Entity Child =
        Rig.Storage().Create(Transform{.Position = glm::vec3(0.0f, 0.0f, 4.0f)}, AudioEmitter{.Clip = Drone});
    Rig.Storage().Add<Parent>(Child, Parent{Root});

    // In Edit, before any tick
    Rig.Frame();
    const AudioSnapshot* Snapshot = &Rig.Shown().Singleton<AudioSnapshot>();
    REQUIRE(Snapshot->Emitters.size() == 1);
    REQUIRE(Snapshot->Emitters[0].Key == Child);
    REQUIRE(Snapshot->Emitters[0].Emitter.Clip == Drone);
    REQUIRE(Snapshot->Emitters[0].Position == glm::vec3(1.0f, 2.0f, 7.0f));
    REQUIRE_FALSE(Snapshot->HasListener);
    REQUIRE(Rig.Engine.GetActiveVoiceCount() == 0);

    // Half a turn around Y, with a scale that must not reach the rotation
    Rig.Storage().Create(Transform{.Position = glm::vec3(5.0f, 0.0f, 0.0f),
                                   .Rotation = SimMath::FromYawPitchRoll(3.14159265f, 0.0f, 0.0f),
                                   .Scale = glm::vec3(3.0f)},
                         AudioListener{});
    Rig.Play();
    Rig.Ticks(2);
    Rig.Frame();
    Snapshot = &Rig.Shown().Singleton<AudioSnapshot>();
    REQUIRE(Snapshot->Tick == 2);
    REQUIRE(Snapshot->Emitters.size() == 1);
    REQUIRE(Snapshot->Emitters[0].Position == glm::vec3(1.0f, 2.0f, 7.0f));
    REQUIRE(Rig.Engine.GetActiveVoiceCount() == 1);
    REQUIRE(Snapshot->HasListener);
    REQUIRE(Snapshot->Listener.Position == glm::vec3(5.0f, 0.0f, 0.0f));
    glm::vec3 Right = Snapshot->Listener.Rotation * glm::vec3(1.0f, 0.0f, 0.0f);
    REQUIRE(Right.x == Catch::Approx(-1.0f));

    // The view of the game turns the ears
    Rig.Shown().Singleton<CameraView>() = CameraView{.Active = true};
    Rig.Frame();
    Right = Rig.Shown().Singleton<AudioSnapshot>().Listener.Rotation * glm::vec3(1.0f, 0.0f, 0.0f);
    REQUIRE(Right.x == Catch::Approx(1.0f));
}

TEST_CASE("Audio world: a saved level keeps its emitters and its music", "[audio][world]")
{
    WorldRig Rig(ExecMode::Direct);
    Rig.Storage().Create(Transform{}, AudioEmitter{.Clip = Drone, .Bus = AudioBus::Ui, .Volume = 0.25f, .Loop = true});
    Rig.Storage().Singleton<BackgroundMusic>() = {.Clip = Pip, .Volume = 0.5f, .FadeSeconds = 2.0f};
    Json Doc = Json::Object();
    REQUIRE(Rig.GetWorld().SaveToJson(Doc, "Test"));
    Rig.Storage().Singleton<BackgroundMusic>() = {};
    REQUIRE(Rig.GetWorld().LoadFromJson(Doc, "Test"));

    REQUIRE(Rig.Storage().Singleton<BackgroundMusic>().Clip == Pip);
    REQUIRE(Rig.Storage().Singleton<BackgroundMusic>().FadeSeconds == 2.0f);
    int Count = 0;
    Rig.Storage().View<AudioEmitter>().Each(
        [&Count](const AudioEmitter& t_Emitter)
        {
            ++Count;
            REQUIRE(t_Emitter.Clip == Drone);
            REQUIRE(t_Emitter.Bus == AudioBus::Ui);
            REQUIRE(t_Emitter.Volume == 0.25f);
            REQUIRE(t_Emitter.Loop);
        });
    REQUIRE(Count == 1);
}
