#include "../Common/AudioTestUtil.h"
#include "../Common/LaunchArgs.h"
#include "AudioDecoder.h"
#include "AudioEngine.h"
#include "AudioOfflineRenderer.h"
#include "AudioSettings.h"
#include "FileSystem.h"
#include "WavWriter.h"

#include <catch2/catch_all.hpp>
#include <filesystem>
#include <map>

using namespace AudioTest;

namespace
{
    AudioSettings Resolve(const std::vector<const char*>& t_Args, const std::map<String, String>& t_Config)
    {
        LaunchOptions Options;
        String Error;
        REQUIRE(TestArgs::ParseLaunchArgs(t_Args, Options, Error));
        AudioSettings Settings;
        const bool bValid = AudioSettings::Resolve(
            Options,
            [&t_Config](const char* t_Key) { return t_Config.contains(t_Key) ? t_Config.at(t_Key) : String(); },
            Settings,
            Error);
        INFO(Error);
        REQUIRE(bValid);
        return Settings;
    }
} // namespace

TEST_CASE("Audio settings: the flags win over the config file", "[audio][settings]")
{
    REQUIRE(Resolve({}, {}).Backend == AudioBackend::Auto);
    REQUIRE(Resolve({}, {}).MasterVolume == 1.0f);

    const std::map<String, String> Config{{"Backend", "alsa"}, {"MasterVolume", "0.5"}, {"MusicVolume", "0.25"}};
    REQUIRE(Resolve({}, Config).Backend == AudioBackend::Alsa);
    REQUIRE(Resolve({}, Config).MasterVolume == 0.5f);
    REQUIRE(Resolve({}, Config).MusicVolume == 0.25f);
    REQUIRE(Resolve({}, Config).UiVolume == 1.0f);

    REQUIRE(Resolve({"--no-audio"}, Config).Backend == AudioBackend::Null);
    REQUIRE(Resolve({"--null-audio"}, Config).Backend == AudioBackend::Null);
    REQUIRE(Resolve({"--volume", "0"}, Config).MasterVolume == 0.0f);
}

TEST_CASE("Audio settings: a bad value names its key", "[audio][settings]")
{
    for (const auto& [Key, Value] : {std::pair<const char*, const char*>{"Backend", "sdl"},
                                     {"MasterVolume", "2"},
                                     {"EffectsVolume", "-0.1"},
                                     {"UiVolume", "loud"},
                                     {"MusicVolume", "nan"}})
    {
        AudioSettings Settings;
        String Error;
        REQUIRE_FALSE(AudioSettings::Resolve(
            LaunchOptions{},
            [&](const char* t_Key) { return String(t_Key) == Key ? String(Value) : String(); },
            Settings,
            Error));
        REQUIRE_THAT(Error, Catch::Matchers::ContainsSubstring(Key));
    }
}

TEST_CASE("Offline renderer: the file has the length of the time, and does not drift", "[audio][wav]")
{
    const std::filesystem::path Path = std::filesystem::temp_directory_path() / "fling_offline_renderer_test.wav";
    AudioEngine Engine;
    REQUIRE(Engine.Start({.Threaded = false, .SampleRate = 48000}));
    AudioOfflineRenderer Renderer(Engine);
    // With no file it only mixes
    Renderer.Render(1'000'000'000);
    REQUIRE(Renderer.CloseFile());

    REQUIRE_FALSE(Renderer.OpenFile("/no/such/folder/out.wav"));
    REQUIRE(Renderer.OpenFile(PathToUtf8(Path)));
    // 1.1 samples each time
    for (int i = 0; i < 1000; ++i)
    {
        Renderer.Render(22'917);
    }
    REQUIRE(Renderer.CloseFile());
    const std::uintmax_t Size = std::filesystem::file_size(Path);
    std::filesystem::remove(Path);
    REQUIRE(Size == 44 + 1100 * 4);
}

TEST_CASE("WAV writer: the decoder reads back what it wrote", "[audio][wav]")
{
    const std::filesystem::path Path = std::filesystem::temp_directory_path() / "fling_wav_writer_test.wav";
    WavWriter Writer;
    REQUIRE(Writer.Open(PathToUtf8(Path), 44100));
    const std::vector<float> First{0.0f, 0.5f, -0.5f, 1.0f};
    const std::vector<float> Second{-1.0f, 2.0f};
    Writer.Write(First);
    Writer.Write(Second);
    REQUIRE(Writer.Close());
    REQUIRE_FALSE(Writer.Close());

    const std::optional<std::vector<std::byte>> Bytes = ReadFileBytes(PathToUtf8(Path));
    std::filesystem::remove(Path);
    REQUIRE(Bytes);
    REQUIRE(Bytes->size() == 44 + 12);
    const std::unique_ptr<AudioDecoder> Decoder = AudioDecoder::Open(*Bytes);
    REQUIRE(Decoder);
    REQUIRE(Decoder->GetFormat() == AudioFormat{.SampleRate = 44100, .Channels = 2});
    REQUIRE(Decoder->GetFrameCount() == 3);
    std::vector<float> Read(6);
    REQUIRE(Decoder->Read(Read.data(), 3) == 3);
    const std::vector<float> Expected{0.0f, 0.5f, -0.5f, 1.0f, -1.0f, 1.0f};
    for (size_t i = 0; i < Expected.size(); ++i)
    {
        REQUIRE(Read[i] == Catch::Approx(Expected[i]).margin(0.0001));
    }

    REQUIRE_FALSE(Writer.Open("/no/such/folder/out.wav", 48000));
}
