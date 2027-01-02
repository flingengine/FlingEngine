#include "../Common/AudioTestUtil.h"
#include "AudioScene.h"
#include "ResourceManager.h"

#include <catch2/catch_all.hpp>
#include <limits>

// The frame side of the audio with no world: the tests fill in the snapshot and send the cues. Each clip has one value
// in all its samples, so the last sample of the output tells which sounds play.

using namespace AudioTest;

namespace
{
    constexpr const char* Long = "Test/SceneLong";     // 0.1, 100 s
    constexpr const char* Short = "Test/SceneShort";   // 0.2, 0.1 s
    constexpr const char* SongA = "Test/SceneSongA";   // 0.3, 1 s
    constexpr const char* SongB = "Test/SceneSongB";   // 0.05, 1 s
    constexpr const char* Counter = "Test/SceneCount"; // 0 to 1 in 1 s: the value tells the place

    void Insert(const char* t_Path, std::vector<float> t_Samples)
    {
        ResourceManager::LoadResource<AudioClip>(
            AssetPath(t_Path), AudioFormat{.SampleRate = Rate, .Channels = 1}, std::move(t_Samples));
    }

    struct SceneRig
    {
        SceneRig()
        {
            Insert(Long, std::vector<float>(size_t{Rate} * 100, 0.1f));
            Insert(Short, std::vector<float>(Rate / 10, 0.2f));
            Insert(SongA, std::vector<float>(Rate, 0.3f));
            Insert(SongB, std::vector<float>(Rate, 0.05f));
            std::vector<float> Ramp(Rate);
            for (uint32 i = 0; i < Rate; ++i)
            {
                Ramp[i] = static_cast<float>(i) / static_cast<float>(Rate);
            }
            Insert(Counter, std::move(Ramp));

            Engine.Start(AudioEngineDesc{.Threaded = false, .SampleRate = Rate});
            Channel->Session = 1;
            Channel->Playing = true;
            Snapshot.Tick = 1;
        }

        /** One frame of a thirtieth of a second. Gives the last sample of the left channel. */
        float Frame(const int t_Count = 1)
        {
            std::vector<float> Out(size_t{Rate} / 30 * 2);
            for (int i = 0; i < t_Count; ++i)
            {
                Scene.Update(Snapshot, Camera);
                Engine.RenderOffline(Out);
            }
            LastFrame = AudioTest::Channel(Out, 0);
            return Out[Out.size() - 2];
        }

        /** A 2D emitter. */
        AudioEmitter& Add(const char* t_Clip, const uint32 t_Entity = 1)
        {
            AudioSnapshot::Item& Item = Snapshot.Emitters.emplace_back();
            Item.Key = Entity::FromBits((uint64{1} << 32) | t_Entity);
            Item.Emitter.Clip = t_Clip;
            Item.Emitter.SpatialBlend = 0.0f;
            return Item.Emitter;
        }

        void Send(const char* t_Clip, const uint64 t_Tick = 1, const AudioBus t_Bus = AudioBus::Effects)
        {
            Channel->Cues.Push(
                StampedCue{.Session = Channel->Session, .Tick = t_Tick, .Cue = {.Clip = t_Clip, .Bus = t_Bus}});
        }

        AudioEngine Engine;
        std::shared_ptr<AudioCueChannel> Channel = std::make_shared<AudioCueChannel>();
        AudioScene Scene{Engine, Channel};
        AudioSnapshot Snapshot;
        ListenerPose Camera;
        std::vector<float> LastFrame;
    };

    Catch::Approx Near(const float t_Value)
    {
        return Catch::Approx(t_Value).margin(0.0005);
    }
} // namespace

TEST_CASE("Audio scene: an emitter plays, stops and starts again", "[audio][scene]")
{
    SceneRig Rig;
    AudioEmitter& Emitter = Rig.Add(Counter);
    Rig.Frame(3);
    REQUIRE(Rig.Frame() == Near(4.0f / 30.0f));

    SECTION("Stopped and then Playing starts from the beginning")
    {
        Emitter.State = AudioState::Stopped;
        REQUIRE(Rig.Frame() == 0.0f);
        Rig.Frame();
        REQUIRE(Rig.Engine.GetActiveVoiceCount() == 0);
        Emitter.State = AudioState::Playing;
        REQUIRE(Rig.Frame() == Near(1.0f / 30.0f));
    }

    SECTION("RestartCount starts from the beginning, also after the end")
    {
        ++Emitter.RestartCount;
        REQUIRE(Rig.Frame() == Near(1.0f / 30.0f));
        Rig.Frame(40);
        REQUIRE(Rig.Frame() == 0.0f);
        REQUIRE(Rig.Engine.GetActiveVoiceCount() == 0);
        ++Emitter.RestartCount;
        REQUIRE(Rig.Frame() == Near(1.0f / 30.0f));
    }

    SECTION("RestartCount does nothing while Stopped")
    {
        Emitter.State = AudioState::Stopped;
        ++Emitter.RestartCount;
        REQUIRE(Rig.Frame(2) == 0.0f);
        REQUIRE(Rig.Engine.GetActiveVoiceCount() == 0);
    }

    SECTION("Paused holds the place")
    {
        Emitter.State = AudioState::Paused;
        Rig.Frame(10);
        REQUIRE(Rig.Frame() == 0.0f);
        Emitter.State = AudioState::Playing;
        // The fade out used 10 ms of the clip
        REQUIRE(Rig.Frame() == Near(5.0f / 30.0f + 0.01f));
    }

    SECTION("Without its entity the sound ends, and does not click")
    {
        Rig.Snapshot.Emitters.clear();
        REQUIRE(Rig.Frame() == 0.0f);
        REQUIRE(LargestStep(Rig.LastFrame, 4.0f / 30.0f) < 0.001f);
        Rig.Frame();
        REQUIRE(Rig.Engine.GetActiveVoiceCount() == 0);
    }

    SECTION("A new volume")
    {
        Emitter.Volume = 0.5f;
        REQUIRE(Rig.Frame() == Near(0.5f * 5.0f / 30.0f));
    }

    SECTION("Another clip takes its place")
    {
        Emitter.Clip = Long;
        REQUIRE(Rig.Frame() == Near(0.1f));
    }
}

TEST_CASE("Audio scene: an emitter held from the start, with no clip, or with a bad clip", "[audio][scene]")
{
    SceneRig Rig;
    AudioEmitter& Emitter = Rig.Add(Counter);
    Emitter.State = AudioState::Paused;
    REQUIRE(Rig.Frame() == 0.0f);
    REQUIRE(Rig.Engine.GetActiveVoiceCount() == 0);
    Emitter.State = AudioState::Playing;
    REQUIRE(Rig.Frame() == Near(1.0f / 30.0f));

    for (const char* const Clip : {"", "Test/NoSuchFile.wav"})
    {
        Emitter.Clip = Clip;
        Emitter.Loop = true;
        REQUIRE(Rig.Frame(3) == 0.0f);
        REQUIRE(Rig.Engine.GetActiveVoiceCount() == 0);
    }
}

TEST_CASE("Audio scene: distance decides which emitters have a voice", "[audio][scene]")
{
    SceneRig Rig;
    AudioEmitter& Emitter = Rig.Add(Long);
    Emitter.SpatialBlend = 1.0f;
    Emitter.MaxDistance = 10.0f;
    Rig.Snapshot.Emitters[0].Position = glm::vec3(100.0f, 0.0f, 0.0f);

    SECTION("A loop waits until it is near, and gives the voice back when it is far")
    {
        Emitter.Loop = true;
        Rig.Frame(2);
        REQUIRE(Rig.Engine.GetActiveVoiceCount() == 0);
        Rig.Snapshot.Emitters[0].Position = glm::vec3(0.0f);
        REQUIRE(Rig.Frame() > 0.05f);
        Rig.Snapshot.Emitters[0].Position = glm::vec3(100.0f, 0.0f, 0.0f);
        REQUIRE(Rig.Frame(2) == 0.0f);
        REQUIRE(Rig.Engine.GetActiveVoiceCount() == 0);
        // A paused one keeps its place, so it keeps its voice
        Rig.Snapshot.Emitters[0].Position = glm::vec3(0.0f);
        Rig.Frame();
        Emitter.State = AudioState::Paused;
        Rig.Snapshot.Emitters[0].Position = glm::vec3(100.0f, 0.0f, 0.0f);
        Rig.Frame(2);
        REQUIRE(Rig.Engine.GetActiveVoiceCount() == 1);
    }

    SECTION("A sound that plays one time does not start late")
    {
        Rig.Frame();
        Rig.Snapshot.Emitters[0].Position = glm::vec3(0.0f);
        REQUIRE(Rig.Frame() == 0.0f);
    }

    SECTION("The ears are at the camera, or at the listener")
    {
        Rig.Camera.Position = glm::vec3(100.0f, 0.0f, 0.0f);
        REQUIRE(Rig.Frame() > 0.05f);
        Rig.Snapshot.HasListener = true;
        REQUIRE(Rig.Frame() == 0.0f);
    }
}

TEST_CASE("Audio scene: a cue plays one time, when its tick is shown", "[audio][scene]")
{
    SceneRig Rig;
    Rig.Send(Short, 3);
    REQUIRE(Rig.Frame() == 0.0f);
    Rig.Snapshot.Tick = 2;
    REQUIRE(Rig.Frame() == 0.0f);
    // The frame side can skip a tick
    Rig.Snapshot.Tick = 5;
    REQUIRE(Rig.Frame() == Near(0.2f));
    REQUIRE(Rig.Frame(10) == 0.0f);
    REQUIRE(Rig.Engine.GetActiveVoiceCount() == 0);
}

TEST_CASE("Audio scene: a cue with a position is in the world, and one without is not", "[audio][scene]")
{
    SceneRig Rig;
    Rig.Camera.Position = glm::vec3(100.0f, 0.0f, 0.0f);
    const auto Send = [&Rig](AudioCue t_Cue)
    {
        Rig.Channel->Cues.Push(StampedCue{.Session = Rig.Channel->Session, .Tick = 1, .Cue = std::move(t_Cue)});
    };

    Send({.Clip = Short, .Position = glm::vec3(0.0f)});
    REQUIRE(Rig.Frame() == 0.0f);
    REQUIRE(Rig.Engine.GetActiveVoiceCount() == 0);

    // On the right, with its full volume
    Send({.Clip = Short, .Position = glm::vec3(110.0f, 0.0f, 0.0f), .MinDistance = 10.0f});
    REQUIRE(Rig.Frame() == Near(0.0f));
    REQUIRE(Rig.Engine.GetActiveVoiceCount() == 1);
    Rig.Frame(10);

    Send({.Clip = Short});
    REQUIRE(Rig.Frame() == Near(0.2f));
}

TEST_CASE("Audio scene: the clip of an emitter loads before the emitter is heard", "[audio][scene]")
{
    SceneRig Rig;
    AudioEmitter& Emitter = Rig.Add("");
    // Each section has its own file, because the resource manager keeps them
    SECTION("It is out of range")
    {
        Emitter.Clip = "Audio/DemoHum.wav";
        Emitter.SpatialBlend = 1.0f;
        Rig.Snapshot.Emitters[0].Position = glm::vec3(1000.0f, 0.0f, 0.0f);
    }
    SECTION("It is stopped")
    {
        Emitter.Clip = "Audio/DemoPing.wav";
        Emitter.State = AudioState::Stopped;
    }
    const auto File = AssetPath(Emitter.Clip).GetId();
    REQUIRE_FALSE(ResourceManager::Get().IsLoaded(File));
    Rig.Frame();
    REQUIRE(ResourceManager::Get().IsLoaded(File));
    REQUIRE(Rig.Engine.GetActiveVoiceCount() == 0);
}

TEST_CASE("Audio scene: the pause of a bus", "[audio][scene]")
{
    SceneRig Rig;

    SECTION("It holds the sounds of its bus only")
    {
        Rig.Add(Counter);
        Rig.Add(Long, 2).Bus = AudioBus::Ui;
        Rig.Frame();
        Rig.Snapshot.Pause.Effects = true;
        REQUIRE(Rig.Frame(5) == Near(0.1f));
        Rig.Snapshot.Pause.Effects = false;
        REQUIRE(Rig.Frame() == Near(0.1f + 2.0f / 30.0f + 0.01f));
    }

    SECTION("An emitter that is paused by itself stays held after it")
    {
        AudioEmitter& Emitter = Rig.Add(Long);
        Rig.Frame();
        Emitter.State = AudioState::Paused;
        Rig.Snapshot.Pause.Effects = true;
        Rig.Frame(2);
        Rig.Snapshot.Pause.Effects = false;
        REQUIRE(Rig.Frame(2) == 0.0f);
        Emitter.State = AudioState::Playing;
        REQUIRE(Rig.Frame() == Near(0.1f));
    }

    SECTION("A cue that comes in the pause plays after it, and one of another bus at once")
    {
        Rig.Snapshot.Pause.Effects = true;
        Rig.Send(Short);
        REQUIRE(Rig.Frame(10) == 0.0f);
        Rig.Send(Short, 1, AudioBus::Ui);
        REQUIRE(Rig.Frame() == Near(0.2f));
        Rig.Frame(5);
        Rig.Snapshot.Pause.Effects = false;
        REQUIRE(Rig.Frame() == Near(0.2f));
        REQUIRE(Rig.Frame(10) == 0.0f);
    }

    SECTION("A cue that plays already is held too")
    {
        Rig.Send(Short);
        Rig.Frame();
        Rig.Snapshot.Pause.Effects = true;
        REQUIRE(Rig.Frame(20) == 0.0f);
        Rig.Snapshot.Pause.Effects = false;
        REQUIRE(Rig.Frame() == Near(0.2f));
    }

    SECTION("The cues that wait have a limit")
    {
        Rig.Snapshot.Pause.Effects = true;
        for (int i = 0; i < 1000; ++i)
        {
            Rig.Send(Short);
        }
        Rig.Frame(2);
        Rig.Snapshot.Pause.Effects = false;
        Rig.Frame();
        REQUIRE(Rig.Engine.GetActiveVoiceCount() == AudioScene::MaxHeldCues);
        Rig.Frame(10);
        REQUIRE(Rig.Engine.GetActiveVoiceCount() == 0);
    }

    SECTION("SetHeld holds everything")
    {
        Rig.Add(Long).Bus = AudioBus::Master;
        Rig.Snapshot.Music = {.Clip = SongA, .FadeSeconds = 0.0f};
        Rig.Send(Short, 1, AudioBus::Ui);
        REQUIRE(Rig.Frame() == Near(0.6f));
        Rig.Scene.SetHeld(true);
        REQUIRE(Rig.Frame(2) == 0.0f);
        Rig.Scene.SetHeld(false);
        REQUIRE(Rig.Frame() == Near(0.6f));
    }
}

TEST_CASE("Audio scene: music crossfades to another clip, and loops", "[audio][scene]")
{
    SceneRig Rig;
    Rig.Snapshot.Music = {.Clip = SongA, .FadeSeconds = 0.0f};
    REQUIRE(Rig.Frame() == Near(0.3f));
    REQUIRE(Rig.Frame(60) == Near(0.3f));

    // Two seconds: after one, half of each
    Rig.Snapshot.Music = {.Clip = SongB, .FadeSeconds = 2.0f};
    REQUIRE(Rig.Frame(30) == Near(0.175f));
    REQUIRE(Rig.Engine.GetActiveVoiceCount() == 2);
    REQUIRE(Rig.Frame(31) == Near(0.05f));
    REQUIRE(Rig.Engine.GetActiveVoiceCount() == 1);

    Rig.Snapshot.Music.Volume = 0.5f;
    REQUIRE(Rig.Frame() == Near(0.025f));

    Rig.Snapshot.Music = {.FadeSeconds = 0.1f};
    REQUIRE(Rig.Frame(5) == 0.0f);
}

TEST_CASE("Audio scene: music that fades out ends when the music is held or play stops", "[audio][scene]")
{
    SceneRig Rig;
    Rig.Snapshot.Music = {.Clip = SongA, .FadeSeconds = 0.0f};
    Rig.Frame(2);
    Rig.Snapshot.Music = {.Clip = SongB, .FadeSeconds = 30.0f};
    REQUIRE(Rig.Frame(2) > 0.25f);
    REQUIRE(Rig.Engine.GetActiveVoiceCount() == 2);

    SECTION("The Music bus is paused")
    {
        Rig.Snapshot.Pause.Music = true;
        REQUIRE(Rig.Frame(2) == 0.0f);
        Rig.Snapshot.Pause.Music = false;
        REQUIRE(Rig.Frame(2) == Near(0.05f));
        REQUIRE(Rig.Engine.GetActiveVoiceCount() == 1);
    }

    SECTION("An overlay starts")
    {
        Rig.Snapshot.Overlay = {.Clip = SongB, .FadeSeconds = 0.0f};
        REQUIRE(Rig.Frame(2) == Near(0.05f));
    }

    SECTION("An overlay starts slowly: the fade takes as long")
    {
        const float Before = Rig.Frame();
        Rig.Snapshot.Overlay = {.Clip = SongB, .FadeSeconds = 2.0f};
        REQUIRE(Rig.Frame() > Before - 0.02f);
        REQUIRE(Rig.Frame(29) == Near(Before / 2.0f).margin(0.03f));
        REQUIRE(Rig.Frame(32) == Near(0.05f));
        REQUIRE(Rig.Engine.GetActiveVoiceCount() == 2);
    }

    SECTION("The music changes when the overlay starts")
    {
        Rig.Snapshot.Music = {.Clip = SongA, .FadeSeconds = 0.0f};
        Rig.Frame(2);
        Rig.Snapshot.Music = {.Clip = SongB, .FadeSeconds = 2.0f};
        Rig.Snapshot.Overlay = {.Clip = SongB, .FadeSeconds = 2.0f};
        REQUIRE(Rig.Frame() > 0.25f);
        REQUIRE(Rig.Frame(61) == Near(0.05f));
    }

    SECTION("Play stops")
    {
        Rig.Channel->Playing = false;
        ++Rig.Channel->Session;
        REQUIRE(Rig.Frame(2) == 0.0f);
        REQUIRE(Rig.Engine.GetActiveVoiceCount() == 0);
    }
}

TEST_CASE("Audio scene: music goes on from its place after the overlay", "[audio][scene]")
{
    SceneRig Rig;
    Rig.Snapshot.Music = {.Clip = Counter, .FadeSeconds = 0.0f};
    REQUIRE(Rig.Frame(6) == Near(6.0f / 30.0f));

    Rig.Snapshot.Overlay = {.Clip = SongB, .FadeSeconds = 0.0f};
    REQUIRE(Rig.Frame() == Near(0.05f));
    REQUIRE(Rig.Frame(100) == Near(0.05f));

    SECTION("The pause of the Music bus holds both")
    {
        Rig.Snapshot.Pause.Music = true;
        REQUIRE(Rig.Frame(2) == 0.0f);
        Rig.Snapshot.Pause.Music = false;
        REQUIRE(Rig.Frame() == Near(0.05f));
    }

    SECTION("Other music that was set under the overlay plays after it")
    {
        Rig.Snapshot.Music = {.Clip = SongA, .FadeSeconds = 0.0f};
        REQUIRE(Rig.Frame(2) == Near(0.05f));
        Rig.Snapshot.Overlay = {.FadeSeconds = 0.0f};
        REQUIRE(Rig.Frame() == Near(0.3f));
        return;
    }

    Rig.Snapshot.Overlay = {.FadeSeconds = 0.0f};
    REQUIRE(Rig.Frame() == Near(7.0f / 30.0f));
}

TEST_CASE("Audio scene: the volumes of the user and of gameplay multiply", "[audio][scene]")
{
    SceneRig Rig;
    Rig.Scene.SetVolume(AudioBus::Master, 0.5f);
    Rig.Scene.SetVolume(AudioBus::Effects, 0.5f);
    Rig.Add(Long);
    Rig.Frame();
    // From the first sample: a run that starts silent must not start with a click
    REQUIRE(Rig.LastFrame[0] == Near(0.025f));

    Rig.Snapshot.Volume = {.Master = 0.5f, .Effects = 2.0f};
    REQUIRE(Rig.Frame() == Near(0.025f));
    Rig.Scene.SetVolume(AudioBus::Master, 0.0f);
    REQUIRE(Rig.Frame() == 0.0f);
    REQUIRE(Rig.Engine.GetActiveVoiceCount() == 1);

    // A number that is no volume cannot break the sound
    Rig.Scene.SetVolume(AudioBus::Master, std::numeric_limits<float>::quiet_NaN());
    Rig.Scene.SetVolume(AudioBus::Effects, 7.0f);
    Rig.Snapshot.Volume = {.Master = std::numeric_limits<float>::quiet_NaN(), .Effects = -1.0f};
    REQUIRE(Rig.Frame() == 0.0f);
    Rig.Snapshot.Volume.Effects = 1.0f;
    REQUIRE(Rig.Frame() == Near(0.1f));
}

TEST_CASE("Audio scene: the end of a play session ends its sounds", "[audio][scene]")
{
    SceneRig Rig;
    Rig.Add(Long).Loop = true;
    Rig.Snapshot.Music = {.Clip = SongA, .FadeSeconds = 0.0f};
    Rig.Send(Short, 1);
    Rig.Send(Short, 100);
    REQUIRE(Rig.Frame() == Near(0.6f));

    // Edit: the entity is still there, and silent
    Rig.Channel->Playing = false;
    ++Rig.Channel->Session;
    REQUIRE(Rig.Frame() == 0.0f);
    Rig.Frame();
    REQUIRE(Rig.Engine.GetActiveVoiceCount() == 0);

    // The cue of tick 100 was for the old session
    Rig.Channel->Playing = true;
    ++Rig.Channel->Session;
    Rig.Snapshot.Tick = 200;
    REQUIRE(Rig.Frame(2) == Near(0.4f));
}

TEST_CASE("Audio scene: a loop waits for a free voice", "[audio][scene]")
{
    SceneRig Rig;
    for (uint32 i = 0; i < AudioSoundVoiceCount; ++i)
    {
        Rig.Send(Short);
    }
    Rig.Frame();
    Rig.Add(Long).Loop = true;
    Rig.Send(Long);
    // Music has its own voices
    Rig.Snapshot.Music = {.Clip = SongA, .FadeSeconds = 0.0f};
    Rig.Frame();
    REQUIRE(Rig.Engine.GetActiveVoiceCount() == AudioSoundVoiceCount + 1);
    REQUIRE(Rig.Frame(6) == Near(0.4f));
}
