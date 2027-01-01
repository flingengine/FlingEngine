#include "AudioClip.h"
#include "AudioDecoder.h"
#include "FileSystem.h"
#include "MathUtils.h"
#include "ResourceManager.h"
#include "Strings/String.h"

#include <catch2/catch_all.hpp>
#include <cmath>
#include <cstring>
#include <optional>
#include <vector>

using namespace Fling;

namespace
{
    // The tone files hold 0.5 s at 44.1 kHz. Left: 440 Hz at 0.5. Right: 880 Hz at 0.25 (scripts/make_demo_audio.py)
    constexpr uint32 ToneRate = 44100;
    constexpr uint64 ToneFrames = ToneRate / 2;

    std::vector<std::byte> ReadTone(const StringView t_Name)
    {
        const std::optional<std::vector<std::byte>> Bytes =
            ReadFileBytes(String(FLING_TEST_AUDIO_DATA_DIR) + "/" + String(t_Name));
        REQUIRE(Bytes);
        return *Bytes;
    }

    float ToneAt(const uint64 t_Frame, const uint32 t_Channel)
    {
        const double Frequency = t_Channel == 0 ? 440.0 : 880.0;
        const double Level = t_Channel == 0 ? 0.5 : 0.25;
        return static_cast<float>(
            Level * std::sin(2.0 * 3.14159265358979 * Frequency * static_cast<double>(t_Frame) / ToneRate));
    }

    std::vector<float> ReadAll(AudioDecoder& t_Decoder, const uint32 t_ChunkFrames)
    {
        std::vector<float> All;
        std::vector<float> Chunk(size_t{t_ChunkFrames} * t_Decoder.GetFormat().Channels);
        while (const uint32 Frames = t_Decoder.Read(Chunk.data(), t_ChunkFrames))
        {
            All.insert(All.end(), Chunk.begin(), Chunk.begin() + size_t{Frames} * t_Decoder.GetFormat().Channels);
        }
        return All;
    }
} // namespace

TEST_CASE("Audio decoders read WAV, Ogg Vorbis and MP3", "[resource][audio]")
{
    const char* const File = GENERATE("tone.wav", "tone.ogg", "tone.mp3");
    CAPTURE(File);
    const std::vector<std::byte> Bytes = ReadTone(File);
    const std::unique_ptr<AudioDecoder> Decoder = AudioDecoder::Open(Bytes);
    REQUIRE(Decoder);
    CHECK(Decoder->GetFormat() == AudioFormat{.SampleRate = ToneRate, .Channels = 2});
    CHECK(Decoder->GetFrameCount() == ToneFrames);

    const std::vector<float> All = ReadAll(*Decoder, 1000);
    REQUIRE(All.size() == ToneFrames * 2);

    // The encoders change the samples a little, mostly at the two ends
    float Worst = 0.0f;
    for (uint64 Frame = 2000; Frame < ToneFrames - 2000; ++Frame)
    {
        for (uint32 Channel = 0; Channel < 2; ++Channel)
        {
            Worst = Math::Max(Worst, std::abs(All[Frame * 2 + Channel] - ToneAt(Frame, Channel)));
        }
    }
    CHECK(Worst < 0.03f);

    SECTION("The chunk size does not change the samples")
    {
        REQUIRE(Decoder->Seek(0));
        CHECK(ReadAll(*Decoder, 333) == All);
    }

    SECTION("Seek goes to the exact frame")
    {
        const uint64 Target = GENERATE(uint64{0}, uint64{1}, uint64{5000}, uint64{12345});
        CAPTURE(Target);
        REQUIRE(Decoder->Seek(Target));
        std::vector<float> Part(2 * 256);
        REQUIRE(Decoder->Read(Part.data(), 256) == 256);
        float Difference = 0.0f;
        for (size_t i = 0; i < Part.size(); ++i)
        {
            Difference = Math::Max(Difference, std::abs(Part[i] - All[Target * 2 + i]));
        }
        CHECK(Difference < 0.001f);
    }

    SECTION("Nothing more comes after the end")
    {
        float Sample[2] = {};
        CHECK(Decoder->Read(Sample, 1) == 0);
    }
}

TEST_CASE("Audio decoders refuse bytes that are not a sound", "[resource][audio]")
{
    CHECK_FALSE(AudioDecoder::Open({}));

    const std::vector<std::byte> Zeros(5000);
    CHECK_FALSE(AudioDecoder::Open(Zeros));

    std::vector<std::byte> Text(5000);
    for (size_t i = 0; i < Text.size(); ++i)
    {
        Text[i] = static_cast<std::byte>("This is not a sound. "[i % 21]);
    }
    CHECK_FALSE(AudioDecoder::Open(Text));

    for (const char* const Magic : {"RIFF", "OggS"})
    {
        std::vector<std::byte> OnlyMagic = Text;
        std::memcpy(OnlyMagic.data(), Magic, 4);
        CHECK_FALSE(AudioDecoder::Open(OnlyMagic));
    }

    SECTION("A file with more than two channels")
    {
        std::vector<std::byte> Wav = ReadTone("tone.wav");
        // The channel count, the bytes of a second and the bytes of a frame, in the format chunk
        const uint16 Channels = 4;
        const uint32 BytesPerSecond = ToneRate * 8;
        const uint16 BlockAlign = 8;
        std::memcpy(Wav.data() + 22, &Channels, sizeof(Channels));
        std::memcpy(Wav.data() + 28, &BytesPerSecond, sizeof(BytesPerSecond));
        std::memcpy(Wav.data() + 32, &BlockAlign, sizeof(BlockAlign));
        CHECK_FALSE(AudioDecoder::Open(Wav));
    }
}

TEST_CASE("Audio decoders stop at the end of a file that was cut", "[resource][audio]")
{
    const char* const File = GENERATE("tone.wav", "tone.ogg", "tone.mp3");
    CAPTURE(File);
    std::vector<std::byte> Bytes = ReadTone(File);
    Bytes.resize(Bytes.size() / 2);
    if (const std::unique_ptr<AudioDecoder> Decoder = AudioDecoder::Open(Bytes))
    {
        CHECK(ReadAll(*Decoder, 512).size() / 2 < ToneFrames);
    }
}

TEST_CASE("AudioClip made from samples", "[resource][audio]")
{
    const AudioClip Clip(AssetPath("Test/Made"), {.SampleRate = 48000, .Channels = 2}, {0.1f, 0.2f, 0.3f, 0.4f, 0.5f});
    CHECK(Clip.IsLoaded());
    CHECK(Clip.GetFrameCount() == 2); // The fifth sample is half a frame
    CHECK(Clip.GetSamples().size() == 4);
    CHECK_FALSE(Clip.CreateDecoder());

    const AudioClip Bad(AssetPath("Test/Bad"), {.SampleRate = 48000, .Channels = 3}, {0.1f, 0.2f, 0.3f});
    CHECK_FALSE(Bad.IsLoaded());
    CHECK(Bad.GetSamples().empty());
}

TEST_CASE("ReadFileBytes", "[core][audio]")
{
    const String Folder = FLING_TEST_AUDIO_DATA_DIR;
    CHECK(ReadFileBytes(Folder + "/tone.wav").value_or(std::vector<std::byte>{}).size() == 44 + ToneFrames * 4);
    CHECK_FALSE(ReadFileBytes(Folder + "/missing.wav"));
    CHECK_FALSE(ReadFileBytes(Folder));
}

// A shipping build looks for Assets next to the executable, and the tests have none there
#ifndef FLING_SHIPPING
TEST_CASE("AudioClip loads from the assets folder", "[resource][audio]")
{
    ResourceManager::Get().Init();

    SECTION("A Decode clip and a Stream clip have the same samples")
    {
        const auto Decoded = std::make_shared<AudioClip>(AssetPath("Audio/DemoMusic.ogg"), AudioLoadMode::Decode);
        const auto Streamed = std::make_shared<AudioClip>(AssetPath("Audio/DemoMusic.ogg"), AudioLoadMode::Stream);
        REQUIRE(Decoded->IsLoaded());
        REQUIRE(Streamed->IsLoaded());
        CHECK(Streamed->GetSamples().empty());
        CHECK(Decoded->GetFrameCount() == Streamed->GetFrameCount());
        CHECK(Decoded->GetFormat() == Streamed->GetFormat());
        const std::unique_ptr<AudioDecoder> Decoder = Streamed->CreateDecoder();
        REQUIRE(Decoder);
        const std::vector<float> Samples = ReadAll(*Decoder, 480);
        CHECK(std::equal(Samples.begin(), Samples.end(), Decoded->GetSamples().begin(), Decoded->GetSamples().end()));
    }

    SECTION("One path is one clip, in the mode that was asked for first")
    {
        const std::shared_ptr<AudioClip> First =
            AudioClip::Load(AssetPath("Audio/DemoPing.wav"), AudioLoadMode::Decode);
        REQUIRE(First);
        CHECK(First->IsLoaded());
        CHECK(AudioClip::Load(AssetPath("./Audio//DemoPing.wav"), AudioLoadMode::Decode) == First);
        const std::shared_ptr<AudioClip> Other =
            AudioClip::Load(AssetPath("Audio/DemoPing.wav"), AudioLoadMode::Stream);
        CHECK(Other == First);
        CHECK(Other->GetMode() == AudioLoadMode::Decode);
    }

    SECTION("A missing file, and a file that is not a sound, are not loaded")
    {
        const std::shared_ptr<AudioClip> Missing = AudioClip::Load(AssetPath("Audio/None.wav"), AudioLoadMode::Decode);
        REQUIRE(Missing);
        CHECK_FALSE(Missing->IsLoaded());
        const std::shared_ptr<AudioClip> Text = AudioClip::Load(AssetPath("TestFile.txt"), AudioLoadMode::Stream);
        REQUIRE(Text);
        CHECK_FALSE(Text->IsLoaded());
        CHECK_FALSE(Text->CreateDecoder());
    }

    SECTION("A path that names another kind of resource gives null")
    {
        ResourceManager::LoadResource<Resource>(AssetPath("Audio/Other"));
        CHECK_FALSE(AudioClip::Load(AssetPath("Audio/Other"), AudioLoadMode::Decode));
    }

    ResourceManager::Get().Shutdown();
}
#endif
