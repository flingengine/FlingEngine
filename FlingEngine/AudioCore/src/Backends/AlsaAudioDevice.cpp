#include "Backends/AudioDevice.h"
#include "Platform.h"

#if FLING_LINUX

#include "DynamicLibrary.h"
#include "Threading/SleepTimer.h"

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

    struct AlsaLibrary
    {
        AlsaLibrary() : File(Fling::DynamicLibrary::Open("libasound.so.2", &Error))
        {
            if (const char* const Missing = File ? Api.Load(File) : nullptr)
            {
                Error = Fling::String("the library has no ") + Missing;
                File.Close();
            }
            if (File)
            {
                Api.snd_lib_error_set_handler(&DropMessage);
            }
        }

        /** Loaded one time and never unloaded: the library loses about 100 KB in each unload. */
        static const AlsaLibrary& Get()
        {
            static const AlsaLibrary* const Library = new AlsaLibrary();
            return *Library;
        }

        /** Why File is not open. */
        Fling::String Error;
        Fling::DynamicLibrary File;
        AlsaApi Api;
    };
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

            AudioOpenResult Open(const AudioDeviceDesc& t_Desc, String& t_OutError) override
            {
                if (!m_Library.File)
                {
                    t_OutError = m_Library.Error;
                    return AudioOpenResult::Failed;
                }

                const unsigned int LatencyUs =
                    static_cast<unsigned int>(uint64{t_Desc.PeriodFrames} * 3 * 1'000'000 / t_Desc.SampleRate);
                // When "default" goes to a sound server that hangs, this waits with no limit. AudioOutput does not come
                // here after NoAnswer, but a user who picks this backend by name can
                int Error = m_Api.snd_pcm_open(&m_Pcm, "default", StreamPlayback, OpenNonBlock);
                if (Error >= 0)
                {
                    Error = m_Api.snd_pcm_set_params(m_Pcm,
                                                     FormatFloatLe,
                                                     AccessInterleaved,
                                                     AudioOutputChannels,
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
                    return AudioOpenResult::Failed;
                }
                m_SampleRate = t_Desc.SampleRate;
                return AudioOpenResult::Ok;
            }

            uint32 GetSampleRate() const override { return m_SampleRate; }

            AudioWriteResult Write(const float* t_Samples, const uint32 t_Frames) override
            {
                const Clock::time_point Deadline = Clock::now() + WriteTimeout;
                uint32 Done = 0;
                bool bWaited = false;
                uint32 IdleRounds = 0;
                while (Done < t_Frames)
                {
                    long Result =
                        m_Api.snd_pcm_writei(m_Pcm, t_Samples + size_t{Done} * AudioOutputChannels, t_Frames - Done);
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
                    if (++IdleRounds > MaxIdleRounds)
                    {
                        // Some devices say that there is room, or that they are ready again, and then take nothing
                        m_Sleep.SleepUntil(Clock::now() + std::chrono::milliseconds(1));
                    }
                    if (Result == 0 || Result == -EAGAIN)
                    {
                        bWaited = true;
                        Result = m_Api.snd_pcm_wait(m_Pcm, static_cast<int>(Left));
                    }
                    // An underrun or a suspend: start again. (snd_pcm_recover can wait with no limit after a suspend)
                    if (Result == -EPIPE || Result == -ESTRPIPE)
                    {
                        Result = m_Api.snd_pcm_prepare(m_Pcm);
                    }
                    if (Result < 0 && Result != -EAGAIN && Result != -EINTR)
                    {
                        return AudioWriteResult::Lost;
                    }
                }
                return bWaited ? AudioWriteResult::Waited : AudioWriteResult::Ok;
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
            /** Tries in one Write that give nothing, before it sleeps between them. */
            static constexpr uint32 MaxIdleRounds = 8;

            const AlsaLibrary& m_Library = AlsaLibrary::Get();
            const AlsaApi& m_Api = m_Library.Api;
            snd_pcm_t* m_Pcm = nullptr;
            uint32 m_SampleRate = 0;
            SleepTimer m_Sleep;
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
