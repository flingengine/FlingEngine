#include "AudioClip.h"
#include "FlingWarnings.h"

#include <cstring>
#include <limits>

// The only file with the decoder implementations. They read from memory only, never from a file handle.
F_WARNING_PUSH
F_CLANG_DISABLE_WARNING("-Wunused-function")
F_GCC_DISABLE_WARNING("-Wunused-function")
F_MSVC_DISABLE_WARNING(4505) // an unused static function

#define DR_WAV_NO_STDIO
#define DR_WAV_NO_WCHAR
#define DR_WAV_IMPLEMENTATION
#include "dr_wav.h"

#define DR_MP3_NO_STDIO
#define DR_MP3_FLOAT_OUTPUT
#define DR_MP3_IMPLEMENTATION
#include "dr_mp3.h"

// The declarations here, and the implementation at the end of the file: it defines macros with one letter
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#define STB_VORBIS_NO_INTEGER_CONVERSION
#define STB_VORBIS_HEADER_ONLY
#include "stb_vorbis.c"
#undef STB_VORBIS_HEADER_ONLY

F_WARNING_POP

namespace Fling
{
    namespace
    {
        bool IsMonoOrStereo(const uint32 t_Channels)
        {
            return t_Channels == 1 || t_Channels == 2;
        }

        class WavDecoder final : public AudioDecoder
        {
        public:
            ~WavDecoder() override
            {
                if (m_Open)
                {
                    drwav_uninit(&m_Wav);
                }
            }

            bool Init(const std::span<const std::byte> t_Bytes)
            {
                m_Open = drwav_init_memory(&m_Wav, t_Bytes.data(), t_Bytes.size(), nullptr) != 0;
                m_Format = {.SampleRate = m_Open ? m_Wav.sampleRate : 0u, .Channels = m_Open ? m_Wav.channels : 0u};
                m_FrameCount = m_Open ? m_Wav.totalPCMFrameCount : 0;
                return m_Open;
            }

            uint32 Read(float* t_Out, const uint32 t_Frames) override
            {
                return static_cast<uint32>(drwav_read_pcm_frames_f32(&m_Wav, t_Frames, t_Out));
            }

            bool Seek(const uint64 t_Frame) override { return drwav_seek_to_pcm_frame(&m_Wav, t_Frame) != 0; }

        private:
            drwav m_Wav{};
            bool m_Open = false;
        };

        class Mp3Decoder final : public AudioDecoder
        {
        public:
            ~Mp3Decoder() override
            {
                if (m_Open)
                {
                    drmp3_uninit(&m_Mp3);
                }
            }

            bool Init(const std::span<const std::byte> t_Bytes)
            {
                m_Open = drmp3_init_memory(&m_Mp3, t_Bytes.data(), t_Bytes.size(), nullptr) != 0;
                m_Format = {.SampleRate = m_Open ? m_Mp3.sampleRate : 0u, .Channels = m_Open ? m_Mp3.channels : 0u};
                m_FrameCount = m_Open ? drmp3_get_pcm_frame_count(&m_Mp3) : 0;
                return m_Open;
            }

            uint32 Read(float* t_Out, const uint32 t_Frames) override
            {
                return static_cast<uint32>(drmp3_read_pcm_frames_f32(&m_Mp3, t_Frames, t_Out));
            }

            bool Seek(const uint64 t_Frame) override
            {
                // From the start each time: the library's own seek counts the encoder's delay as part of the sound
                return drmp3_seek_to_pcm_frame(&m_Mp3, 0) != 0 &&
                       drmp3_read_pcm_frames_f32(&m_Mp3, t_Frame, nullptr) == t_Frame;
            }

        private:
            drmp3 m_Mp3{};
            bool m_Open = false;
        };

        class VorbisDecoder final : public AudioDecoder
        {
        public:
            ~VorbisDecoder() override { stb_vorbis_close(m_Vorbis); }

            bool Init(const std::span<const std::byte> t_Bytes)
            {
                if (t_Bytes.size() > static_cast<size_t>(std::numeric_limits<int>::max()))
                {
                    return false;
                }
                m_Vorbis = stb_vorbis_open_memory(reinterpret_cast<const unsigned char*>(t_Bytes.data()),
                                                  static_cast<int>(t_Bytes.size()),
                                                  nullptr,
                                                  nullptr);
                if (m_Vorbis == nullptr)
                {
                    return false;
                }
                const stb_vorbis_info Info = stb_vorbis_get_info(m_Vorbis);
                m_Format = {.SampleRate = Info.sample_rate, .Channels = static_cast<uint32>(Info.channels)};
                m_FrameCount = stb_vorbis_stream_length_in_samples(m_Vorbis);
                return true;
            }

            uint32 Read(float* t_Out, const uint32 t_Frames) override
            {
                const int Channels = static_cast<int>(m_Format.Channels);
                uint32 Done = 0;
                while (Done < t_Frames)
                {
                    const int Frames =
                        stb_vorbis_get_samples_float_interleaved(m_Vorbis,
                                                                 Channels,
                                                                 t_Out + size_t{Done} * m_Format.Channels,
                                                                 static_cast<int>(t_Frames - Done) * Channels);
                    if (Frames <= 0)
                    {
                        break;
                    }
                    Done += static_cast<uint32>(Frames);
                }
                return Done;
            }

            bool Seek(const uint64 t_Frame) override
            {
                if (t_Frame == 0)
                {
                    return stb_vorbis_seek_start(m_Vorbis) != 0;
                }
                return t_Frame <= std::numeric_limits<unsigned int>::max() &&
                       stb_vorbis_seek(m_Vorbis, static_cast<unsigned int>(t_Frame)) != 0;
            }

        private:
            stb_vorbis* m_Vorbis = nullptr;
        };

        template <class T>
        std::unique_ptr<AudioDecoder> TryOpen(const std::span<const std::byte> t_Bytes)
        {
            auto Decoder = std::make_unique<T>();
            if (Decoder->Init(t_Bytes) && Decoder->GetFormat().SampleRate > 0 &&
                IsMonoOrStereo(Decoder->GetFormat().Channels))
            {
                return Decoder;
            }
            return nullptr;
        }

        bool StartsWith(const std::span<const std::byte> t_Bytes, const char (&t_Magic)[5])
        {
            return t_Bytes.size() >= 4 && std::memcmp(t_Bytes.data(), t_Magic, 4) == 0;
        }
    } // namespace

    std::unique_ptr<AudioDecoder> AudioDecoder::Open(const std::span<const std::byte> t_Bytes)
    {
        if (StartsWith(t_Bytes, "OggS"))
        {
            return TryOpen<VorbisDecoder>(t_Bytes);
        }
        if (StartsWith(t_Bytes, "RIFF") || StartsWith(t_Bytes, "RF64") || StartsWith(t_Bytes, "RIFX"))
        {
            return TryOpen<WavDecoder>(t_Bytes);
        }
        // An MP3 file has no fixed first bytes, so it is last
        return TryOpen<Mp3Decoder>(t_Bytes);
    }
} // namespace Fling

F_WARNING_PUSH
F_CLANG_DISABLE_WARNING("-Wall")
F_CLANG_DISABLE_WARNING("-Wextra")
F_GCC_DISABLE_WARNING("-Wunused-value")
F_GCC_DISABLE_WARNING("-Wmaybe-uninitialized")
F_MSVC_DISABLE_WARNING(4244) // a conversion that can lose data
F_MSVC_DISABLE_WARNING(4245) // a signed value to an unsigned type
F_MSVC_DISABLE_WARNING(4456) // a local variable that hides another one
F_MSVC_DISABLE_WARNING(4457)
F_MSVC_DISABLE_WARNING(4701) // a variable that may have no value
F_MSVC_DISABLE_WARNING(4703)
#include "stb_vorbis.c"
F_WARNING_POP
