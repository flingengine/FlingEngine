#include "FileSystem.h"
#include "MixerRig.h"

#include <catch2/catch_all.hpp>
#include <limits>

using namespace AudioTest;
using Catch::Approx;

TEST_CASE("The mixer plays a clip as it is", "[audio][mixer]")
{
    MixerRig Rig;
    const std::shared_ptr<AudioClip> Clip = MakeClip({0.1f, -0.2f, 0.3f, -0.4f, 0.5f, -0.6f}, 2);
    Rig.Play({.Clip = Clip});
    const std::vector<float> Out = Rig.Render(5);
    CHECK(Out == std::vector<float>{0.1f, -0.2f, 0.3f, -0.4f, 0.5f, -0.6f, 0.0f, 0.0f, 0.0f, 0.0f});

    REQUIRE(Rig.Released.size() == 1);
    CHECK(Rig.Released[0].Clip == Clip);
    CHECK(Rig.Released[0].Voice == VoiceHandle{0, 1});
}

TEST_CASE("The mixer adds voices and keeps the sum in range", "[audio][mixer]")
{
    MixerRig Rig;
    Rig.Play({.Clip = MakeConstant(100, 0.25f)});
    Rig.Play({.Clip = MakeConstant(100, 0.5f)});
    CHECK(Rig.Render(10)[0] == Approx(0.75f));
    Rig.Play({.Clip = MakeConstant(100, 0.5f)});
    CHECK(Rig.Render(10)[0] == 1.0f);
}

TEST_CASE("The way that frames are split into blocks does not change the samples", "[audio][mixer]")
{
    const auto Run = [](const std::vector<uint32>& t_Blocks)
    {
        MixerRig Rig;
        Rig.Play({.Clip = MakeSine(0.02f, 700.0f, 44100), .Pitch = 1.3f, .Loop = true, .FadeInSeconds = 0.05f});
        const VoiceHandle Second = Rig.Play({.Clip = MakeSine(1.0f, 200.0f)});
        std::vector<float> All = Rig.Render(480);
        Rig.Send(SetVoiceGainsRequest{Second, {0.2f, 0.1f, 0.0f, 0.3f}});
        Rig.Send(SetVoicePitchRequest{Second, 0.7f});
        Rig.Send(SetBusVolumeRequest{AudioBus::Master, 0.5f});
        for (const uint32 Frames : t_Blocks)
        {
            const std::vector<float> Block = Rig.Render(Frames);
            All.insert(All.end(), Block.begin(), Block.end());
        }
        return All;
    };
    CHECK(Run({4800}) == Run({1, 2, 3, 477, 480, 1000, 2837}));
}

TEST_CASE("A loop goes from the last sample to the first", "[audio][mixer]")
{
    MixerRig Rig;
    const VoiceHandle Voice = Rig.Play({.Clip = MakeClip({0.1f, 0.2f, 0.3f}), .Loop = true});
    CHECK(Channel(Rig.Render(8), 0) == std::vector<float>{0.1f, 0.2f, 0.3f, 0.1f, 0.2f, 0.3f, 0.1f, 0.2f});
    CHECK(Channel(Rig.Render(2), 0) == std::vector<float>{0.3f, 0.1f});
    CHECK(Rig.Released.empty());

    SECTION("Between two samples it uses the first one after the last one")
    {
        MixerRig Half;
        Half.Play({.Clip = MakeClip({0.0f, 1.0f}), .Pitch = 0.5f, .Loop = true});
        CHECK(Channel(Half.Render(5), 0) == std::vector<float>{0.0f, 0.5f, 1.0f, 0.5f, 0.0f});
    }

    SECTION("Stop ends it")
    {
        Rig.Send(StopVoiceRequest{Voice});
        CHECK(Peak(Rig.Render(10)) == 0.0f);
        CHECK(Rig.Released.size() == 1);
    }
}

TEST_CASE("Pitch and the rate of the clip change the length", "[audio][mixer]")
{
    const auto LengthOf = [](const uint32 t_ClipRate, const float t_Pitch)
    {
        MixerRig Rig;
        Rig.Play({.Clip = MakeClip(std::vector<float>(1000, 0.5f), 1, t_ClipRate), .Pitch = t_Pitch});
        const std::vector<float> Out = Channel(Rig.Render(20000), 0);
        return static_cast<double>(std::count_if(Out.begin(), Out.end(), [](const float t_S) { return t_S > 0.0f; }));
    };
    CHECK(LengthOf(48000, 1.0f) == 1000.0);
    CHECK(LengthOf(48000, 2.0f) == 500.0);
    CHECK(LengthOf(48000, 0.5f) == 2000.0);
    CHECK(LengthOf(24000, 1.0f) == 2000.0);
    CHECK(LengthOf(96000, 1.0f) == 500.0);
    CHECK(LengthOf(44100, 1.0f) == Approx(1000.0 * 48000 / 44100).margin(1.0));

    SECTION("A pitch that makes no sense plays at a safe one")
    {
        CHECK(LengthOf(48000, std::numeric_limits<float>::quiet_NaN()) == 1000.0);
        CHECK(LengthOf(48000, 1000.0f) == 125.0);
        CHECK(LengthOf(48000, -1.0f) == 20000.0);
    }
}

TEST_CASE("Volumes of buses", "[audio][mixer]")
{
    MixerRig Rig;
    Rig.Play({.Clip = MakeConstant(100000, 0.25f), .Bus = AudioBus::Music});
    Rig.Play({.Clip = MakeConstant(100000, 0.5f), .Bus = AudioBus::Ui});
    CHECK(Rig.Render(480)[0] == Approx(0.75f));

    Rig.Send(SetBusVolumeRequest{AudioBus::Music, 0.0f});
    Rig.Render(480);
    CHECK(Rig.Render(1)[0] == Approx(0.5f));

    Rig.Send(SetBusVolumeRequest{AudioBus::Master, 0.5f});
    Rig.Render(480);
    CHECK(Rig.Render(1)[0] == Approx(0.25f));

    SECTION("A voice on the Master bus gets the Master volume one time")
    {
        MixerRig Other;
        Other.Send(SetBusVolumeRequest{AudioBus::Master, 0.5f});
        Other.Render(480);
        Other.Play({.Clip = MakeConstant(100, 0.5f), .Bus = AudioBus::Master});
        CHECK(Other.Render(1)[0] == Approx(0.25f));
    }

    SECTION("A volume that is not a number is silence")
    {
        Rig.Send(SetBusVolumeRequest{AudioBus::Master, std::numeric_limits<float>::quiet_NaN()});
        Rig.Render(480);
        CHECK(Rig.Render(1)[0] == 0.0f);
    }
}

TEST_CASE("A change of gain is a ramp and not a step", "[audio][mixer]")
{
    MixerRig Rig;
    const VoiceHandle Voice = Rig.Play({.Clip = MakeConstant(100000, 0.5f)});
    Rig.Render(480);

    // 0.5 in 10 ms (480 frames), and a little more for the rounding
    constexpr float RampStep = 0.5f / 480.0f * 1.01f;
    Rig.Send(SetVoiceGainsRequest{Voice, {0.0f, 0.0f, 0.0f, 0.0f}});
    const std::vector<float> Down = Channel(Rig.Render(480), 0);
    CHECK(LargestStep(Down, 0.5f) <= RampStep);
    CHECK(Down.back() == 0.0f);

    Rig.Send(SetVoiceGainsRequest{Voice, {}});
    CHECK(LargestStep(Channel(Rig.Render(480), 0)) <= RampStep);

    // A new goal in the middle of a ramp starts from the gain of now
    Rig.Send(SetBusVolumeRequest{AudioBus::Master, 0.0f});
    const std::vector<float> First = Channel(Rig.Render(200), 0);
    Rig.Send(SetBusVolumeRequest{AudioBus::Master, 1.0f});
    const std::vector<float> Second = Channel(Rig.Render(480), 0);
    CHECK(LargestStep(First, 0.5f) <= RampStep);
    CHECK(LargestStep(Second, First.back()) <= RampStep);
    CHECK(Second.back() == Approx(0.5f));
}

TEST_CASE("Fades in and out", "[audio][mixer]")
{
    MixerRig Rig;
    const VoiceHandle Voice = Rig.Play({.Clip = MakeConstant(100000, 0.5f), .FadeInSeconds = 0.1f});
    const std::vector<float> In = Channel(Rig.Render(4800), 0);
    CHECK(In[0] < 0.001f);
    CHECK(In[2400] == Approx(0.25f).margin(0.01f));
    CHECK(In[4799] == Approx(0.5f).margin(0.01f));
    CHECK(LargestStep(In) < 0.0002f);

    Rig.Send(StopVoiceRequest{Voice, 0.1f});
    const std::vector<float> Out = Channel(Rig.Render(4900), 0);
    CHECK(Out[2400] == Approx(0.25f).margin(0.01f));
    CHECK(Out[4899] == 0.0f);
    CHECK(LargestStep(Out, 0.5f) < 0.0002f);
    CHECK(Rig.Released.size() == 1);
}

TEST_CASE("Pause holds the place in the clip", "[audio][mixer]")
{
    constexpr float FadeSeconds = 0.01f;
    constexpr float Unit = 1.0f / 65536.0f;

    SECTION("A decoded clip: no sample is lost or repeated")
    {
        MixerRig Rig;
        const VoiceHandle Voice = Rig.Play({.Clip = MakeCounter(40000)});
        const float LastBefore = Channel(Rig.Render(1000), 0).back();
        CHECK(LastBefore == 1000 * Unit);

        Rig.Send(SetVoicePausedRequest{Voice, true, FadeSeconds});
        Rig.Render(480);
        CHECK(Peak(Rig.Render(5000)) == 0.0f);

        // The fade out read 479 samples: its last step is silent, and reads none. The fade in reads the next 480
        Rig.Send(SetVoicePausedRequest{Voice, false, FadeSeconds});
        Rig.Render(480);
        const std::vector<float> After = Channel(Rig.Render(100), 0);
        CHECK(After[0] / Unit == Approx(1000 + 479 + 480 + 1).margin(2.0));
        CHECK(After[99] - After[0] == Approx(99 * Unit));
        CHECK(Rig.Released.empty());
    }

    SECTION("The whole clip plays, with a pause in it")
    {
        // A loop of pauses must not change how many samples the voice reads
        MixerRig Rig;
        const VoiceHandle Voice = Rig.Play({.Clip = MakeConstant(20000)});
        uint32 Audible = 0;
        for (uint32 i = 0; i < 200 && Rig.Released.empty(); ++i)
        {
            if (i % 8 == 2)
            {
                Rig.Send(SetVoicePausedRequest{Voice, true, FadeSeconds});
            }
            if (i % 8 == 6)
            {
                Rig.Send(SetVoicePausedRequest{Voice, false, FadeSeconds});
            }
            for (const float Sample : Channel(Rig.Render(480), 0))
            {
                Audible += Sample > 0.0f ? 1 : 0;
            }
        }
        CHECK(Rig.Released.size() == 1);
        CHECK(Audible == 20000);
    }

    SECTION("No click")
    {
        MixerRig Rig;
        const VoiceHandle Voice = Rig.Play({.Clip = MakeConstant(40000)});
        Rig.Render(1000);
        Rig.Send(SetVoicePausedRequest{Voice, true, FadeSeconds});
        CHECK(LargestStep(Channel(Rig.Render(1000), 0), 0.5f) <= 0.5f / 480.0f * 1.01f);
        Rig.Send(SetVoicePausedRequest{Voice, false, FadeSeconds});
        CHECK(LargestStep(Channel(Rig.Render(1000), 0)) <= 0.5f / 480.0f * 1.01f);
    }

    SECTION("A voice that starts paused keeps its sharp start")
    {
        MixerRig Rig;
        const VoiceHandle Voice = Rig.Play({.Clip = MakeConstant(1000), .Paused = true});
        CHECK(Peak(Rig.Render(5000)) == 0.0f);
        Rig.Send(SetVoicePausedRequest{Voice, false, FadeSeconds});
        CHECK(Rig.Render(1)[0] == 0.5f);
    }

    SECTION("A paused voice can be stopped")
    {
        MixerRig Rig;
        const VoiceHandle Voice = Rig.Play({.Clip = MakeConstant(1000), .Loop = true});
        Rig.Render(10);
        Rig.Send(SetVoicePausedRequest{Voice, true, FadeSeconds});
        Rig.Render(1000);
        CHECK(Rig.Released.empty());
        Rig.Send(StopVoiceRequest{Voice, 5.0f});
        Rig.Render(1);
        CHECK(Rig.Released.size() == 1);
    }
}

TEST_CASE("The mixer refuses what it cannot play and gives it back", "[audio][mixer]")
{
    MixerRig Rig;
    const std::shared_ptr<AudioClip> Clip = MakeConstant(100000);
    const VoiceHandle Voice = Rig.Play({.Clip = Clip});

    // The slot is in use
    Rig.Send(PlayVoiceRequest{.Voice = {Voice.Index, 2}, .Clip = Clip});
    // No such slot, no clip, and a clip with no samples
    Rig.Send(PlayVoiceRequest{.Voice = {AudioVoiceCount, 1}, .Clip = Clip});
    Rig.Send(PlayVoiceRequest{.Voice = {5, 1}});
    Rig.Send(PlayVoiceRequest{.Voice = {5, 1}, .Clip = MakeClip({})});
    Rig.Render(10);
    CHECK(Rig.Released.size() == 4);

    // An old handle does nothing
    Rig.Send(StopVoiceRequest{{Voice.Index, 7}});
    Rig.Send(SetVoicePausedRequest{{Voice.Index, 7}, true});
    CHECK(Rig.Render(10)[0] == 0.5f);
}

TEST_CASE("Gains that are not numbers are silence", "[audio][mixer]")
{
    MixerRig Rig;
    constexpr float NaN = std::numeric_limits<float>::quiet_NaN();
    constexpr float Infinite = std::numeric_limits<float>::infinity();
    Rig.Play({.Clip = MakeConstant(1000), .Gains = {NaN, Infinite, -1.0f, 1.0f}});
    const std::vector<float> Out = Rig.Render(100);
    CHECK(Peak(Channel(Out, 0)) == 0.0f);
    CHECK(Peak(Channel(Out, 1)) == 0.5f);
}

TEST_CASE("Another output rate keeps the place and the speed", "[audio][mixer]")
{
    MixerRig Rig;
    Rig.Play({.Clip = MakeCounter(40000)});
    Rig.Render(1000);
    Rig.Mixer.SetSampleRate(Rate / 2);
    const std::vector<float> Out = Channel(Rig.Render(3), 0);
    CHECK(Out[0] == Approx(1001.0f / 65536.0f));
    CHECK(Out[1] == Approx(1003.0f / 65536.0f));
}

// The clip is a file in the assets folder, which a shipping build looks for next to the executable
#ifndef FLING_SHIPPING
TEST_CASE("A streamed clip sounds the same as a decoded one", "[audio][mixer][stream]")
{
    const char* const File = GENERATE("Audio/DemoMusic.ogg", "Audio/DemoMenu.mp3", "Audio/DemoPing.wav");
    const float Pitch = GENERATE(1.0f, 0.77f, 3.1f);
    CAPTURE(File, Pitch);
    const auto Decoded = std::make_shared<AudioClip>(AssetPath(File), AudioLoadMode::Decode);
    const auto Streamed = std::make_shared<AudioClip>(AssetPath(File), AudioLoadMode::Stream);
    REQUIRE(Decoded->IsLoaded());

    MixerRig A;
    MixerRig B;
    const VoiceHandle VoiceA = A.Play({.Clip = Decoded, .Pitch = Pitch, .Loop = true});
    const VoiceHandle VoiceB = B.Play({.Clip = Streamed, .Pitch = Pitch, .Loop = true});

    // Two and a half times through the file, with a pause in the middle
    const uint32 Frames = static_cast<uint32>(2.5 * static_cast<double>(Decoded->GetFrameCount()) * Rate /
                                              Decoded->GetFormat().SampleRate / Pitch);
    CHECK(Peak(A.Render(100)) == Peak(B.Render(100)));
    bool bSame = A.Render(Frames / 2) == B.Render(Frames / 2);
    for (const bool bPaused : {true, false})
    {
        A.Send(SetVoicePausedRequest{VoiceA, bPaused, 0.01f});
        B.Send(SetVoicePausedRequest{VoiceB, bPaused, 0.01f});
        bSame = bSame && A.Render(3000) == B.Render(3000);
    }
    bSame = bSame && A.Render(Frames / 2) == B.Render(Frames / 2);
    CHECK(bSame);
}

TEST_CASE("A streamed clip that does not loop ends", "[audio][mixer][stream]")
{
    const auto Clip = std::make_shared<AudioClip>(AssetPath("Audio/DemoMenu.mp3"), AudioLoadMode::Stream);
    REQUIRE(Clip->IsLoaded());
    MixerRig Rig;
    Rig.Play({.Clip = Clip});
    const uint32 Frames =
        static_cast<uint32>(static_cast<double>(Clip->GetFrameCount()) * Rate / Clip->GetFormat().SampleRate);
    Rig.Render(Frames - 100);
    CHECK(Rig.Released.empty());
    Rig.Render(200);
    REQUIRE(Rig.Released.size() == 1);
    CHECK(Rig.Released[0].Stream != nullptr);
}
#endif

TEST_CASE("A sample that is not a number is silent", "[audio][mixer]")
{
    MixerRig Rig;
    Rig.Play({.Clip = MakeConstant(100, std::numeric_limits<float>::quiet_NaN())});
    REQUIRE(Peak(Rig.Render(50)) == 0.0f);

    // And it does not take the other sounds with it
    Rig.Play({.Clip = MakeConstant(100, 0.5f)});
    for (const float Sample : Rig.Render(40))
    {
        REQUIRE(Sample == 0.5f);
    }
}
