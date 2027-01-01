#include "../Common/AudioTestUtil.h"
#include "../Common/CountingNew.h"
#include "AudioEngine.h"
#include "AudioOutput.h"
#include "Backends/AudioDevice.h"
#include "FlingPaths.h"
#include "Logger.h"
#include "Profiler.h"
#include "Profiling/ProfileCapture.h"
#include "Profiling/ProfilerBackend.h"
#include "Threading/ThreadManager.h"

#include <algorithm>
#include <atomic>
#include <catch2/catch_all.hpp>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <map>
#include <system_error>
#include <thread>

using namespace AudioTest;
using namespace std::chrono_literals;

namespace
{
    /** What the fake devices do. The test thread writes it while the audio thread reads it. */
    struct FakeWorld
    {
        std::atomic<bool> CanOpen{true};
        std::atomic<bool> NoAnswer{false};
        std::atomic<bool> IsLost{false};
        std::atomic<bool> IsStuck{false};
        std::atomic<uint32> SampleRate{48000};
        std::atomic<int> Opened{0};
        std::atomic<int> Closed{0};
        std::atomic<uint64> Written{0};
        std::atomic<uint32> LastFrames{0};
        std::atomic<int> LastBackend{-1};
        std::atomic<float> Peak{0.0f};
    };

    class FakeDevice final : public AudioDevice
    {
    public:
        FakeDevice(FakeWorld& t_World, const AudioBackend t_Backend) : m_World(t_World), m_Backend(t_Backend) {}

        AudioOpenResult Open(const AudioDeviceDesc&, String& t_OutError) override
        {
            if (m_World.NoAnswer)
            {
                std::this_thread::sleep_for(100ms);
                t_OutError = "no answer";
                return AudioOpenResult::NoAnswer;
            }
            if (!m_World.CanOpen)
            {
                t_OutError = "not now";
                return AudioOpenResult::Failed;
            }
            m_World.IsLost = false;
            ++m_World.Opened;
            m_World.LastBackend = static_cast<int>(m_Backend);
            return AudioOpenResult::Ok;
        }

        uint32 GetSampleRate() const override { return m_World.SampleRate; }

        AudioWriteResult Write(const float* t_Samples, const uint32 t_Frames) override
        {
            std::this_thread::sleep_for(1ms);
            if (m_World.IsLost)
            {
                return AudioWriteResult::Lost;
            }
            if (m_World.IsStuck)
            {
                return AudioWriteResult::Timeout;
            }
            for (uint32 i = 0; i < t_Frames * 2; ++i)
            {
                m_World.Peak = Math::Max(m_World.Peak.load(), std::abs(t_Samples[i]));
            }
            m_World.Written += t_Frames;
            m_World.LastFrames = t_Frames;
            return AudioWriteResult::Ok;
        }

        void Close() override { ++m_World.Closed; }

    private:
        FakeWorld& m_World;
        const AudioBackend m_Backend;
    };

    bool WaitUntil(const std::function<bool()>& t_Done)
    {
        const auto Deadline = std::chrono::steady_clock::now() + 10s;
        while (!t_Done())
        {
            if (std::chrono::steady_clock::now() > Deadline)
            {
                return false;
            }
            std::this_thread::sleep_for(1ms);
        }
        return true;
    }

    std::vector<float> Render(AudioEngine& t_Engine, const uint32 t_Frames)
    {
        std::vector<float> Out(size_t{t_Frames} * 2);
        t_Engine.RenderOffline(Out);
        t_Engine.CollectEnded();
        return Out;
    }

    struct LoggerScope
    {
        LoggerScope() { Logger::Get().Init(); }
    };
} // namespace

TEST_CASE("Audio backend names", "[audio][engine]")
{
    AudioBackend Backend = AudioBackend::Null;
    CHECK(ParseAudioBackend("pulse", Backend));
    CHECK(Backend == AudioBackend::Pulse);
    CHECK_FALSE(ParseAudioBackend("Pulse", Backend));
    CHECK_FALSE(ParseAudioBackend("", Backend));
    CHECK(Backend == AudioBackend::Pulse);
}

TEST_CASE("An offline engine gives out voices and takes them back", "[audio][engine]")
{
    const LoggerScope Log;
    AudioEngine Engine;
    REQUIRE(Engine.Start({.Threaded = false}));
    CHECK_FALSE(Engine.IsThreaded());

    const std::shared_ptr<AudioClip> Clip = MakeConstant(1000);
    CHECK_FALSE(Engine.PlayVoice({}).IsValid());
    CHECK_FALSE(Engine.PlayVoice({.Clip = MakeClip({})}).IsValid());

    const VoiceHandle First = Engine.PlayVoice({.Clip = Clip});
    REQUIRE(First.IsValid());
    CHECK(Engine.IsActive(First));
    CHECK(Render(Engine, 999)[0] == 0.5f);
    CHECK(Engine.IsActive(First));
    Render(Engine, 2);
    CHECK_FALSE(Engine.IsActive(First));
    CHECK(Clip.use_count() == 1);

    // The slot is used again with another generation, so the old handle does nothing
    const VoiceHandle Second = Engine.PlayVoice({.Clip = Clip});
    CHECK(Second.Index == First.Index);
    CHECK(Second != First);
    Engine.StopVoice(First, 0.0f);
    CHECK(Render(Engine, 10)[0] == 0.5f);

    SECTION("Sounds cannot take the voices of music")
    {
        uint32 Count = 1;
        while (Engine.PlayVoice({.Clip = Clip, .Loop = true}).IsValid())
        {
            ++Count;
        }
        CHECK(Count == AudioSoundVoiceCount);
        CHECK(Engine.PlayVoice({.Clip = Clip, .UseMusicVoices = true}).IsValid());
        CHECK(Engine.GetActiveVoiceCount() == AudioSoundVoiceCount + 1);

        // A voice that is free again can be used at once
        Engine.StopVoice(Second, 0.0f);
        Render(Engine, 1);
        CHECK(Engine.PlayVoice({.Clip = Clip}).IsValid());
    }

    SECTION("Stop frees every clip")
    {
        Engine.PlayVoice({.Clip = Clip, .Loop = true});
        Engine.Stop();
        CHECK(Clip.use_count() == 1);
        CHECK(Engine.GetActiveVoiceCount() == 0);
        CHECK_FALSE(Engine.IsActive(Second));
    }
}

#if !defined(FLING_SHIPPING) && FLING_TEST_COUNT_ALLOCATIONS
// The decoders use the operator new of the engine too, so it counts what they take
TEST_CASE("Mixing takes no memory from the heap", "[audio][engine][memory]")
{
    const LoggerScope Log;
    AudioEngine Engine;
    REQUIRE(Engine.Start({.Threaded = false}));
    std::vector<VoiceHandle> Voices;
    for (int i = 0; i < 20; ++i)
    {
        Voices.push_back(
            Engine.PlayVoice({.Clip = MakeSine(0.1f), .Pitch = 1.0f + 0.01f * static_cast<float>(i), .Loop = true}));
    }
    for (const char* const File : {"Audio/DemoMusic.ogg", "Audio/DemoMenu.mp3"})
    {
        const auto Music = std::make_shared<AudioClip>(AssetPath(File), AudioLoadMode::Stream);
        REQUIRE(Music->IsLoaded());
        Engine.PlayVoice({.Clip = Music, .Loop = true, .UseMusicVoices = true});
    }
    std::vector<float> Out(960);
    const auto Frame = [&]()
    {
        for (const VoiceHandle Voice : Voices)
        {
            Engine.SetVoiceGains(Voice, {0.1f, 0.0f, 0.0f, 0.1f});
        }
        Engine.RenderOffline(Out);
        Engine.CollectEnded();
    };
    Frame();
    Frame();

    // 10 s: both streams go back to their start
    g_Allocations = 0;
    g_CountAllocations = true;
    for (int i = 0; i < 1000; ++i)
    {
        Frame();
    }
    g_CountAllocations = false;
    CHECK(g_Allocations == 0);
}
#endif

TEST_CASE("The audio thread is a named thread of the engine, from Start to Stop", "[audio][engine][threads]")
{
    const LoggerScope Log;
    const auto IsThere = []()
    {
        const std::vector<ThreadInfo> Threads = ThreadManager::GetThreads();
        return std::any_of(
            Threads.begin(), Threads.end(), [](const ThreadInfo& t_Each) { return t_Each.Name == "Audio Thread"; });
    };
    AudioEngine Engine;
    CHECK_FALSE(IsThere());
    REQUIRE(Engine.Start({.Threaded = false}));
    CHECK_FALSE(IsThere());
    REQUIRE(Engine.Start({.Backend = AudioBackend::Null}));
    CHECK(IsThere());
    Engine.Stop();
    CHECK_FALSE(IsThere());
}

TEST_CASE("The audio thread plays with the null device", "[audio][engine][threads]")
{
    const LoggerScope Log;
    AudioEngine Engine;
    REQUIRE(Engine.Start({.Backend = AudioBackend::Null}));
    CHECK(Engine.IsThreaded());

    const std::shared_ptr<AudioClip> Clip = MakeConstant(Rate / 20);
    const auto Start = std::chrono::steady_clock::now();
    const VoiceHandle Voice = Engine.PlayVoice({.Clip = Clip});
    const VoiceHandle Loop = Engine.PlayVoice({.Clip = Clip, .Loop = true});
    CHECK(WaitUntil(
        [&]()
        {
            Engine.SetVoiceGains(Loop, {});
            Engine.CollectEnded();
            return !Engine.IsActive(Voice);
        }));
    // It plays at the speed of a real device: 50 ms of sound take about 50 ms, and not no time
    CHECK(std::chrono::steady_clock::now() - Start > 30ms);
    CHECK(Engine.IsActive(Loop));

    // Stop with a voice that plays and requests that wait
    Engine.PlayVoice({.Clip = Clip});
    Engine.Stop();
    CHECK(Clip.use_count() == 1);
    CHECK_FALSE(Engine.IsThreaded());

    // It can start again
    REQUIRE(Engine.Start({.Backend = AudioBackend::Null}));
    CHECK(Engine.PlayVoice({.Clip = Clip}).IsValid());
}

#if WITH_PROFILER
TEST_CASE("A profile capture has the cost of the audio thread", "[audio][engine][threads][profiler]")
{
    const LoggerScope Log;
    const auto Music = std::make_shared<AudioClip>(AssetPath("Audio/DemoMusic.ogg"), AudioLoadMode::Stream);
    REQUIRE(Music->IsLoaded());
    const String File = PathToUtf8(std::filesystem::temp_directory_path() / "fling_audio_thread.flingprof");
    FakeWorld World;
    AudioEngineDesc Desc;
    Desc.MakeDevice = [&](const AudioBackend t_Backend)
    {
        return std::make_unique<FakeDevice>(World, t_Backend);
    };

    REQUIRE(Profiler::StartCapture(File) == File);
    AudioEngine Engine;
    REQUIRE(Engine.Start(Desc));
    Engine.PlayVoice({.Clip = MakeConstant(1000), .Loop = true});
    Engine.PlayVoice({.Clip = MakeConstant(1000), .Loop = true, .Paused = true});
    Engine.PlayVoice({.Clip = Music, .Loop = true, .UseMusicVoices = true});
    CHECK(WaitUntil([&]() { return World.Written > Rate / 5; }));
    Engine.Stop();
    Profiler::StopCapture();

    String Error;
    REQUIRE(ProfilerBackend::WaitForCapture(Error));
    ProfileCapture Capture;
    const bool bLoaded = ProfileCapture::Load(File, Capture, Error);
    std::error_code Ignored;
    std::filesystem::remove(PathFromUtf8(File), Ignored);
    INFO(Error);
    REQUIRE(bLoaded);

    const auto Thread =
        std::find_if(Capture.Threads.begin(),
                     Capture.Threads.end(),
                     [](const ProfileCapture::ThreadData& t_Each) { return t_Each.Name == "Audio Thread"; });
    REQUIRE(Thread != Capture.Threads.end());
    // Each scope of the thread, and the scope around it
    std::map<String, String> Around;
    for (const ProfileCapture::Scope& Each : Thread->Scopes)
    {
        Around[Capture.Names[Each.Name]] =
            Each.Parent == ProfileCapture::NoParent ? "" : Capture.Names[Thread->Scopes[Each.Parent].Name];
    }
    const std::map<String, String> Expected{{"Audio.OpenDevice", ""},
                                            {"Audio.Block", ""},
                                            {"Audio.Mix", "Audio.Block"},
                                            {"Audio.Decode", "Audio.Mix"},
                                            {"Audio.DeviceWait", ""}};
    CHECK(Around == Expected);

    std::map<String, double> Most;
    for (const ProfileCapture::Sample& Each : Capture.Samples)
    {
        double& Highest = Most[Capture.Names[Each.Name]];
        Highest = Math::Max(Highest, Each.Value);
    }
    // The voice that is paused does not count
    CHECK(Most["Audio.VoicesPlaying"] == 2.0);
    CHECK(Most["Audio.StreamsPlaying"] == 1.0);
}
#endif

TEST_CASE("The audio thread picks a backend that opens", "[audio][engine][threads]")
{
    const LoggerScope Log;
    FakeWorld World;
    std::atomic<int> Asked{0};
    AudioEngineDesc Desc;
    Desc.MakeDevice = [&](const AudioBackend t_Backend) -> std::unique_ptr<AudioDevice>
    {
        ++Asked;
        // The first one of the list is not there
        if (Asked == 1 && t_Backend != AudioBackend::Wasapi)
        {
            return nullptr;
        }
        return std::make_unique<FakeDevice>(World, t_Backend);
    };
    AudioEngine Engine;

    SECTION("The next one is tried, and the samples go to it")
    {
        REQUIRE(Engine.Start(Desc));
        Engine.PlayVoice({.Clip = MakeConstant(1000), .Loop = true});
        CHECK(WaitUntil([&]() { return World.Peak > 0.4f; }));
        CHECK(World.Opened == 1);
        Engine.Stop();
        CHECK(World.Closed == 1);
    }

    SECTION("With no device the sounds still end on time")
    {
        World.CanOpen = false;
        REQUIRE(Engine.Start(Desc));
        const VoiceHandle Voice = Engine.PlayVoice({.Clip = MakeConstant(1000)});
        CHECK(WaitUntil(
            [&]()
            {
                Engine.CollectEnded();
                return !Engine.IsActive(Voice);
            }));
        CHECK(World.Opened == 0);
        CHECK(World.Written == 0);

        // The user connects one
        World.CanOpen = true;
        CHECK(WaitUntil([&]() { return World.Written > 0; }));
    }

    SECTION("A backend that is named is the only one tried")
    {
        Asked = 1;
        Desc.Backend = AudioBackend::Alsa;
        REQUIRE(Engine.Start(Desc));
        CHECK(WaitUntil([&]() { return World.LastBackend == static_cast<int>(AudioBackend::Alsa); }));
        Engine.Stop();
        CHECK(Asked == 2);
    }

    SECTION("A device that is lost opens again, also at another rate")
    {
        REQUIRE(Engine.Start(Desc));
        const VoiceHandle Voice = Engine.PlayVoice({.Clip = MakeConstant(1000), .Loop = true});
        CHECK(WaitUntil([&]() { return World.Written > 0; }));
        World.SampleRate = 44100;
        World.IsLost = true;
        CHECK(WaitUntil([&]() { return World.Opened == 2; }));
        CHECK(WaitUntil([&]() { return World.LastFrames == 441; }));
        World.Peak = 0.0f;
        CHECK(WaitUntil([&]() { return World.Peak > 0.4f; }));
        Engine.CollectEnded();
        CHECK(Engine.IsActive(Voice));
    }

    SECTION("A device that is lost for some time does not stop the mixer")
    {
        REQUIRE(Engine.Start(Desc));
        CHECK(WaitUntil([&]() { return World.Written > 0; }));
        World.CanOpen = false;
        World.IsLost = true;
        CHECK(WaitUntil([&]() { return World.Closed == 1; }));
        const VoiceHandle Voice = Engine.PlayVoice({.Clip = MakeConstant(1000)});
        CHECK(WaitUntil(
            [&]()
            {
                Engine.CollectEnded();
                return !Engine.IsActive(Voice);
            }));
        World.CanOpen = true;
        CHECK(WaitUntil([&]() { return World.Opened == 2; }));
    }

    SECTION("A device that takes nothing counts as lost")
    {
        REQUIRE(Engine.Start(Desc));
        World.IsStuck = true;
        CHECK(WaitUntil([&]() { return World.Opened >= 2; }));
        World.IsStuck = false;
        const uint64 Before = World.Written;
        CHECK(WaitUntil([&]() { return World.Written > Before; }));
    }
}

TEST_CASE("The output opens devices again without holding up the mixer", "[audio][engine][threads]")
{
    const LoggerScope Log;
    FakeWorld World;
    std::vector<AudioBackend> Asked;
    AudioOutput Output(AudioBackend::Auto,
                       Rate,
                       [&](const AudioBackend t_Backend)
                       {
                           Asked.push_back(t_Backend);
                           return std::make_unique<FakeDevice>(World, t_Backend);
                       });
    const std::vector<float> Period(960);
    const auto WriteFor = [&](const std::chrono::milliseconds t_Time)
    {
        uint32 Count = 0;
        const auto End = std::chrono::steady_clock::now() + t_Time;
        for (; std::chrono::steady_clock::now() < End; ++Count)
        {
            Output.Write(Period.data(), 480);
        }
        return Count;
    };

    SECTION("A server that does not answer is the last one tried, and is not tried often")
    {
        World.NoAnswer = true;
        Output.Open();
        CHECK(Asked.size() == 1);
        CHECK(Output.GetBackend() == AudioBackend::Null);
        // The next try is soon. After that they come later and later: about 1, 2, 3 and 4 s, and not each second
        WriteFor(1500ms);
        CHECK(Asked.size() == 2);
        World.NoAnswer = false;
        CHECK(WaitUntil(
            [&]()
            {
                Output.Write(Period.data(), 480);
                return Output.GetBackend() != AudioBackend::Null;
            }));
    }

    SECTION("A lost backend is the only one tried at first")
    {
        Output.Open();
        const AudioBackend First = Output.GetBackend();
        WriteFor(1100ms);
        World.CanOpen = false;
        World.IsLost = true;
        WriteFor(1500ms);
        CHECK(Output.GetBackend() == AudioBackend::Null);
        CHECK(Asked.size() >= 2);
        CHECK(std::count(Asked.begin(), Asked.end(), First) == static_cast<std::ptrdiff_t>(Asked.size()));
    }

    SECTION("After some time the other backends are tried too")
    {
        Output.Open();
        const AudioBackend First = Output.GetBackend();
        WriteFor(1100ms);
        World.CanOpen = false;
        World.IsLost = true;
        const bool bOthers = First != AudioBackend::Wasapi; // the only one of Windows
        CHECK(WaitUntil(
            [&]()
            {
                Output.Write(Period.data(), 480);
                return !bOthers || Asked.back() != First;
            }));
    }

    SECTION("A device that opens and is gone at once is tried less and less")
    {
        Output.Open();
        const auto End = std::chrono::steady_clock::now() + 4s;
        while (std::chrono::steady_clock::now() < End)
        {
            World.IsLost = true;
            Output.Write(Period.data(), 480);
        }
        // At 0, 1 and 3 s. Each second would be 4 or more
        CHECK(World.Opened >= 2);
        CHECK(World.Opened <= 3);
    }

    SECTION("A device that takes nothing rests between the tries")
    {
        Output.Open();
        World.IsStuck = true;
        CHECK(WaitUntil(
            [&]()
            {
                Output.Write(Period.data(), 480);
                return Output.GetBackend() == AudioBackend::Null;
            }));
        // 10 writes of 1 ms or more were lost, and the rest is 5 times as long
        const auto Rest = std::chrono::steady_clock::now();
        CHECK(WaitUntil(
            [&]()
            {
                Output.Write(Period.data(), 480);
                return Output.GetBackend() != AudioBackend::Null;
            }));
        CHECK(std::chrono::steady_clock::now() - Rest >= 40ms);
    }
    Output.Close();
}

TEST_CASE("A device that opens slowly does not hold up the start", "[audio][engine][threads]")
{
    const LoggerScope Log;
    FakeWorld World;
    std::atomic<bool> LetGo{false};
    AudioEngineDesc Desc;
    Desc.Backend = AudioBackend::Pulse;
    Desc.MakeDevice = [&](const AudioBackend t_Backend)
    {
        // A time limit, so that a start that waits for this fails the test and does not hang it
        WaitUntil([&]() { return LetGo.load(); });
        return std::make_unique<FakeDevice>(World, t_Backend);
    };
    AudioEngine Engine;
    REQUIRE(Engine.Start(Desc));
    CHECK(World.Opened == 0);
    Engine.PlayVoice({.Clip = MakeConstant(1000), .Loop = true});
    LetGo = true;
    CHECK(WaitUntil([&]() { return World.Peak > 0.4f; }));
}

TEST_CASE("The output keeps real time only when the device does not", "[audio][engine][threads]")
{
    using Clock = std::chrono::steady_clock;

    /** Takes one period in each t_Period, or never waits. It counts the time that the output spends between writes. */
    class PacedDevice final : public AudioDevice
    {
    public:
        PacedDevice(const std::chrono::milliseconds t_Period, Clock::duration& t_Between)
            : m_Period(t_Period), m_Between(t_Between)
        {
        }
        AudioOpenResult Open(const AudioDeviceDesc&, String&) override
        {
            m_Next = m_Left = Clock::now();
            return AudioOpenResult::Ok;
        }
        uint32 GetSampleRate() const override { return Rate; }
        AudioWriteResult Write(const float*, uint32) override
        {
            m_Between += Clock::now() - m_Left;
            // Not a sleep: on Windows a short one can take 15 ms, and then this device would be a slow one
            m_Next += m_Period;
            const bool bWaits = Clock::now() < m_Next;
            while (Clock::now() < m_Next)
            {
                std::this_thread::yield();
            }
            m_Left = Clock::now();
            return bWaits ? AudioWriteResult::Waited : AudioWriteResult::Ok;
        }
        void Close() override {}

    private:
        const std::chrono::milliseconds m_Period;
        Clock::duration& m_Between;
        Clock::time_point m_Next;
        Clock::time_point m_Left;
    };

    const LoggerScope Log;
    const std::vector<float> Period(960);
    const auto HeldBack = [&](const std::chrono::milliseconds t_Period, const int t_Count)
    {
        Clock::duration Between{0};
        AudioOutput Output(
            AudioBackend::Pulse, Rate, [&](AudioBackend) { return std::make_unique<PacedDevice>(t_Period, Between); });
        Output.Open();
        for (int i = 0; i < t_Count; ++i)
        {
            Output.Write(Period.data(), 480);
        }
        return Between;
    };

    // 4 s of sound, and the device plays it in 2.4 s. A device whose clock is a little fast gives the same case after
    // an hour. The output must not hold it back (for more than a second here), or its buffer runs empty
    CHECK(HeldBack(6ms, 400) < 600ms);

    // 1 s of sound, and the device takes it in no time. All but what a device can buffer waits
    CHECK(HeldBack(0ms, 100) > 400ms);
}

// Hidden: it needs a sound device. Run it by hand, and listen:
//   FLING_AUDIO_BACKEND=pulse ./build/FlingTests/bin/AudioCoreTests "[device]"
TEST_CASE("The real device plays a tone", "[.][audio][device]")
{
    const LoggerScope Log;
    const char* const Name = std::getenv("FLING_AUDIO_BACKEND");
    AudioEngineDesc Desc;
    REQUIRE(ParseAudioBackend(Name != nullptr ? Name : "auto", Desc.Backend));

    AudioEngine Engine;
    REQUIRE(Engine.Start(Desc));
    const auto Start = std::chrono::steady_clock::now();
    const VoiceHandle Voice = Engine.PlayVoice({.Clip = MakeSine(2.0f), .Gains = {0.5f, 0.0f, 0.0f, 0.5f}});
    CHECK(WaitUntil(
        [&]()
        {
            Engine.CollectEnded();
            return !Engine.IsActive(Voice);
        }));
    const std::chrono::duration<double> Seconds = std::chrono::steady_clock::now() - Start;
    CAPTURE(Seconds.count());
    CHECK(Seconds > 1.8s);
    CHECK(Seconds < 2.3s);
}
