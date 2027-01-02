#include "AudioClip.h"
#include "AudioDecoder.h"
#include "FileSystem.h"
#include "Logger.h"
#include "MathUtils.h"
#include "Profiler.h"
#include "ResourceManager.h"
#include "Strings/String.h"

#include <optional>
#include <utility>

namespace Fling
{
    namespace
    {
        /** The most memory to take before the samples are there: the length in a file's header can be wrong. */
        constexpr uint64 MaxReserveFrames = 1u << 22;

        constexpr uint32 DecodeChunkFrames = 16384;
    } // namespace

    std::shared_ptr<AudioClip> AudioClip::Load(const AssetPath& t_Path, const AudioLoadMode t_Mode)
    {
        if (const std::shared_ptr<Resource> Existing = ResourceManager::Get().GetResource(t_Path.GetId()))
        {
            std::shared_ptr<AudioClip> Clip = std::dynamic_pointer_cast<AudioClip>(Existing);
            if (!Clip)
            {
                F_LOG_ERROR("'{}' is not a sound", t_Path);
            }
            else if (Clip->GetMode() != t_Mode && !std::exchange(Clip->m_ToldOtherMode, true))
            {
                F_LOG_ERROR("Sound '{}' is loaded as {} and cannot also be used as {}. Use a second file",
                            t_Path,
                            Clip->GetMode() == AudioLoadMode::Stream ? "music" : "an effect",
                            t_Mode == AudioLoadMode::Stream ? "music" : "an effect");
            }
            return Clip;
        }
        return ResourceManager::LoadResource<AudioClip>(t_Path, t_Mode);
    }

    AudioClip::AudioClip(const AssetPath& t_Path, const AudioLoadMode t_Mode) : Resource(t_Path), m_Mode(t_Mode)
    {
        LoadFile();
    }

    AudioClip::AudioClip(const AssetPath& t_Path, const AudioFormat& t_Format, std::vector<float> t_Samples)
        : Resource(t_Path), m_Format(t_Format), m_Samples(std::move(t_Samples))
    {
        if (m_Format.SampleRate == 0 || m_Format.Channels < 1 || m_Format.Channels > 2)
        {
            F_LOG_ERROR("Sound '{}' has {} channels at {} Hz", GetAssetPath(), m_Format.Channels, m_Format.SampleRate);
            m_Samples.clear();
            return;
        }
        m_FrameCount = m_Samples.size() / m_Format.Channels;
        m_Samples.resize(static_cast<size_t>(m_FrameCount) * m_Format.Channels);
    }

    std::unique_ptr<AudioDecoder> AudioClip::CreateDecoder() const
    {
        return m_Mode == AudioLoadMode::Stream && IsLoaded() ? AudioDecoder::Open(m_Encoded) : nullptr;
    }

    void AudioClip::LoadFile()
    {
        FLING_PROFILE_SCOPE("Audio.LoadClip");
        const String FilePath = GetFilepathReleativeToAssets();
        std::optional<std::vector<std::byte>> Bytes = ReadFileBytes(FilePath);
        if (!Bytes)
        {
            F_LOG_ERROR("Failed to open sound: {}", FilePath);
            return;
        }

        const std::unique_ptr<AudioDecoder> Decoder = AudioDecoder::Open(*Bytes);
        if (!Decoder || Decoder->GetFrameCount() == 0)
        {
            F_LOG_ERROR("Sound {} is not a mono or stereo WAV, MP3 or Ogg Vorbis file with samples", FilePath);
            return;
        }
        m_Format = Decoder->GetFormat();

        if (m_Mode == AudioLoadMode::Stream)
        {
            m_FrameCount = Decoder->GetFrameCount();
            m_Encoded = std::move(*Bytes);
            return;
        }

        const size_t Channels = m_Format.Channels;
        m_Samples.reserve(static_cast<size_t>(Math::Min(Decoder->GetFrameCount(), MaxReserveFrames)) * Channels);
        while (true)
        {
            const size_t Before = m_Samples.size();
            m_Samples.resize(Before + DecodeChunkFrames * Channels);
            const uint32 Read = Decoder->Read(m_Samples.data() + Before, DecodeChunkFrames);
            m_Samples.resize(Before + Read * Channels);
            if (Read < DecodeChunkFrames)
            {
                break;
            }
        }
        m_Samples.shrink_to_fit();
        m_FrameCount = m_Samples.size() / Channels;
        if (m_FrameCount != Decoder->GetFrameCount())
        {
            F_LOG_WARN(
                "Sound {} is damaged: {} of {} frames could be read", FilePath, m_FrameCount, Decoder->GetFrameCount());
        }
    }
} // namespace Fling
