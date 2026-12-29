#include "Backends/AudioDevice.h"
#include "Platform.h"

#if FLING_LINUX

#include "AudioMixer.h"
#include "DynamicLibrary.h"

#include <cerrno>
#include <chrono>

// ALSA, loaded at run time, so the build needs no ALSA headers, and the engine runs on a machine that does not have it.

struct snd_pcm_t;

namespace
{
    // The parts of the ALSA binary interface that are used here
    constexpr int StreamPlayback = 0;
    constexpr int OpenNonBlock = 1;
    constexpr int FormatFloatLe = 14;
    constexpr int AccessInterleaved = 3;

    struct AlsaApi
    {
#define FLING_ALSA(t_Return, t_Name, t_Arguments) t_Return(*t_Name) t_Arguments = nullptr;
#include "Backends/AlsaFunctions.inl"
#undef FLING_ALSA

        /** Null when every function is there, else the name of the first one that is not. */
        const char* Load(const Fling::DynamicLibrary& t_Library)
        {
            const char* Missing = nullptr;
#define FLING_ALSA(t_Return, t_Name, t_Arguments)                                                                      \
    t_Name = t_Library.SymbolAs<t_Return(*) t_Arguments>(#t_Name);                                                     \
    Missing = Missing == nullptr && t_Name == nullptr ? #t_Name : Missing;
#include "Backends/AlsaFunctions.inl"
#undef FLING_ALSA
            return Missing;
        }
    };

    /** The library writes its errors to the console by default. Open reports them in the log. */
    void DropMessage(const char*, int, const char*, int, const char*, ...)
    {
    }
} // namespace

namespace Fling
{
    namespace
    {
        using Clock = std::chrono::steady_clock;

        class AlsaAudioDevice final : public AudioDevice
        {
        public:
            ~AlsaAudioDevice() override { Close(); }

            bool Open(const AudioDeviceDesc& t_Desc, String& t_OutError) override
            {
                m_Library = DynamicLibrary::Open("libasound.so.2", &t_OutError);
                if (!m_Library)
                {
                    return false;
                }
                if (const char* const Missing = m_Api.Load(m_Library))
                {
                    t_OutError = String("the library has no ") + Missing;
                    return false;
                }

                m_Api.snd_lib_error_set_handler(&DropMessage);
                const unsigned int LatencyUs =
                    static_cast<unsigned int>(uint64{t_Desc.PeriodFrames} * 3 * 1'000'000 / t_Desc.SampleRate);
                int Error = m_Api.snd_pcm_open(&m_Pcm, "default", StreamPlayback, OpenNonBlock);
                if (Error >= 0)
                {
                    Error = m_Api.snd_pcm_set_params(m_Pcm,
                                                     FormatFloatLe,
                                                     AccessInterleaved,
                                                     AudioMixer::OutputChannels,
                                                     t_Desc.SampleRate,
                                                     1, // let the library convert the rate
                                                     LatencyUs);
                }
                else
                {
                    m_Pcm = nullptr;
                }
                if (Error < 0)
                {
                    t_OutError = m_Api.snd_strerror(Error);
                    Close();
                    return false;
                }
                m_SampleRate = t_Desc.SampleRate;
                return true;
            }

            uint32 GetSampleRate() const override { return m_SampleRate; }

            AudioWriteResult Write(const float* t_Samples, const uint32 t_Frames) override
            {
                const Clock::time_point Deadline = Clock::now() + WriteTimeout;
                uint32 Done = 0;
                while (Done < t_Frames)
                {
                    long Result = m_Api.snd_pcm_writei(
                        m_Pcm, t_Samples + size_t{Done} * AudioMixer::OutputChannels, t_Frames - Done);
                    if (Result > 0)
                    {
                        Done += static_cast<uint32>(Result);
                        continue;
                    }
                    const auto Left =
                        std::chrono::duration_cast<std::chrono::milliseconds>(Deadline - Clock::now()).count();
                    if (Left <= 0)
                    {
                        return AudioWriteResult::Timeout;
                    }
                    if (Result == 0 || Result == -EAGAIN)
                    {
                        Result = m_Api.snd_pcm_wait(m_Pcm, static_cast<int>(Left));
                    }
                    // An underrun or a suspend: start again. Any other error is a device that is gone
                    if (Result < 0 && m_Api.snd_pcm_recover(m_Pcm, static_cast<int>(Result), 1) < 0)
                    {
                        return AudioWriteResult::Lost;
                    }
                }
                return AudioWriteResult::Ok;
            }

            void Close() override
            {
                if (m_Pcm != nullptr)
                {
                    // Not a drain: it would wait
                    m_Api.snd_pcm_drop(m_Pcm);
                    m_Api.snd_pcm_close(m_Pcm);
                    m_Pcm = nullptr;
                }
            }

        private:
            DynamicLibrary m_Library;
            AlsaApi m_Api;
            snd_pcm_t* m_Pcm = nullptr;
            uint32 m_SampleRate = 0;
        };
    } // namespace

    std::unique_ptr<AudioDevice> CreateAlsaAudioDevice()
    {
        return std::make_unique<AlsaAudioDevice>();
    }
} // namespace Fling

#else

namespace Fling
{
    std::unique_ptr<AudioDevice> CreateAlsaAudioDevice()
    {
        return nullptr;
    }
} // namespace Fling

#endif // FLING_LINUX
