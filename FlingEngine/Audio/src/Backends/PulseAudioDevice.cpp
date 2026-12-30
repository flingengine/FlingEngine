#include "Backends/AudioDevice.h"
#include "Platform.h"

#if FLING_LINUX

#include "AudioMixer.h"
#include "DynamicLibrary.h"
#include "MathUtils.h"

#include <chrono>
#include <cstddef>

// PulseAudio, loaded at run time, so the build needs no PulseAudio headers, and the engine runs on a machine that does
// not have it. PipeWire has the same server interface.
//
// This is the asynchronous interface, and not the simple one: a write of the simple interface waits with no limit when
// the server hangs, and then the audio thread could not stop.

struct pa_mainloop;
struct pa_mainloop_api;
struct pa_context;
struct pa_stream;

namespace
{
    // The parts of the PulseAudio binary interface that are used here. They have not changed since version 1.0
    struct pa_sample_spec
    {
        int format;
        uint32 rate;
        uint8 channels;
    };

    struct pa_buffer_attr
    {
        uint32 maxlength;
        uint32 tlength;
        uint32 prebuf;
        uint32 minreq;
        uint32 fragsize;
    };

    constexpr int SampleFloat32Le = 5;
    constexpr int ContextNoAutoSpawn = 0x0001;
    constexpr int ContextReady = 4;
    constexpr int ContextFailed = 5;
    constexpr int StreamAdjustLatency = 0x2000;
    constexpr int StreamReady = 2;
    constexpr int StreamFailed = 3;
    constexpr int SeekRelative = 0;
    constexpr uint32 ServerDefault = 0xFFFFFFFFu;

    struct PulseApi
    {
#define FLING_PULSE(t_Return, t_Name, t_Arguments) t_Return(*t_Name) t_Arguments = nullptr;
#include "Backends/PulseFunctions.inl"
#undef FLING_PULSE

        /** Null when every function is there, else the name of the first one that is not. */
        const char* Load(const Fling::DynamicLibrary& t_Library)
        {
            const char* Missing = nullptr;
#define FLING_PULSE(t_Return, t_Name, t_Arguments)                                                                     \
    t_Name = t_Library.SymbolAs<t_Return(*) t_Arguments>(#t_Name);                                                     \
    Missing = Missing == nullptr && t_Name == nullptr ? #t_Name : Missing;
#include "Backends/PulseFunctions.inl"
#undef FLING_PULSE
            return Missing;
        }
    };

    struct PulseLibrary
    {
        PulseLibrary() : File(Fling::DynamicLibrary::Open("libpulse.so.0", &Error))
        {
            if (const char* const Missing = File ? Api.Load(File) : nullptr)
            {
                Error = Fling::String("the library has no ") + Missing;
                File.Close();
            }
        }

        /** Loaded one time and never unloaded, so a try to open a lost device again is cheap. */
        static const PulseLibrary& Get()
        {
            static const PulseLibrary* const Library = new PulseLibrary();
            return *Library;
        }

        /** Why File is not open. */
        Fling::String Error;
        Fling::DynamicLibrary File;
        PulseApi Api;
    };
} // namespace

namespace Fling
{
    namespace
    {
        using Clock = std::chrono::steady_clock;

        class PulseAudioDevice final : public AudioDevice
        {
        public:
            ~PulseAudioDevice() override { Close(); }

            AudioOpenResult Open(const AudioDeviceDesc& t_Desc, String& t_OutError) override
            {
                const Clock::time_point Deadline = Clock::now() + OpenTimeout;
                if (OpenStream(t_Desc, Deadline, t_OutError))
                {
                    return AudioOpenResult::Ok;
                }
                Close();
                return Clock::now() >= Deadline ? AudioOpenResult::NoAnswer : AudioOpenResult::Failed;
            }

            uint32 GetSampleRate() const override { return m_SampleRate; }

            AudioWriteResult Write(const float* t_Samples, const uint32 t_Frames) override
            {
                const Clock::time_point Deadline = Clock::now() + WriteTimeout;
                uint32 Done = 0;
                bool bWaited = false;
                while (Done < t_Frames)
                {
                    if (!Iterate(std::chrono::microseconds(0)) || !IsStreamReady())
                    {
                        return AudioWriteResult::Lost;
                    }
                    const size_t RoomBytes = m_Api.pa_stream_writable_size(m_Stream);
                    if (RoomBytes == static_cast<size_t>(-1))
                    {
                        return AudioWriteResult::Lost;
                    }
                    // Also a part of a period: the server plays only when its buffer is full, and the size of the
                    // buffer is the server's choice
                    const uint32 Now =
                        static_cast<uint32>(Math::Min<size_t>(RoomBytes / FrameBytes, size_t{t_Frames} - Done));
                    if (Now > 0)
                    {
                        if (m_Api.pa_stream_write(m_Stream,
                                                  t_Samples + size_t{Done} * AudioMixer::OutputChannels,
                                                  Now * FrameBytes,
                                                  nullptr,
                                                  0,
                                                  SeekRelative) < 0)
                        {
                            return AudioWriteResult::Lost;
                        }
                        Done += Now;
                        continue;
                    }
                    const Clock::time_point Time = Clock::now();
                    if (Time >= Deadline)
                    {
                        return AudioWriteResult::Timeout;
                    }
                    bWaited = true;
                    if (!Iterate(std::chrono::duration_cast<std::chrono::microseconds>(Deadline - Time)))
                    {
                        return AudioWriteResult::Lost;
                    }
                }
                // Send the samples now, and not in the next Write
                if (!Iterate(std::chrono::microseconds(0)))
                {
                    return AudioWriteResult::Lost;
                }
                return bWaited ? AudioWriteResult::Waited : AudioWriteResult::Ok;
            }

            void Close() override
            {
                if (m_Stream != nullptr)
                {
                    m_Api.pa_stream_disconnect(m_Stream);
                    m_Api.pa_stream_unref(m_Stream);
                    m_Stream = nullptr;
                }
                if (m_Context != nullptr)
                {
                    m_Api.pa_context_disconnect(m_Context);
                    m_Api.pa_context_unref(m_Context);
                    m_Context = nullptr;
                }
                if (m_Loop != nullptr)
                {
                    m_Api.pa_mainloop_free(m_Loop);
                    m_Loop = nullptr;
                }
            }

        private:
            static constexpr size_t FrameBytes = AudioMixer::OutputChannels * sizeof(float);

            /** The longest time that the server has to answer. The mixer waits too, so it is short. */
            static constexpr std::chrono::seconds OpenTimeout{1};

            bool OpenStream(const AudioDeviceDesc& t_Desc, const Clock::time_point t_Deadline, String& t_OutError)
            {
                if (!m_Library.File)
                {
                    t_OutError = m_Library.Error;
                    return false;
                }

                m_Loop = m_Api.pa_mainloop_new();
                m_Context = m_Loop != nullptr ? m_Api.pa_context_new(m_Api.pa_mainloop_get_api(m_Loop), "Fling Engine")
                                              : nullptr;
                if (m_Context == nullptr)
                {
                    t_OutError = "out of memory";
                    return false;
                }
                if (m_Api.pa_context_connect(m_Context, nullptr, ContextNoAutoSpawn, nullptr) < 0 ||
                    !WaitFor([this]() { return m_Api.pa_context_get_state(m_Context); },
                             ContextReady,
                             ContextFailed,
                             t_Deadline))
                {
                    t_OutError = LastError();
                    return false;
                }

                const pa_sample_spec Format{.format = SampleFloat32Le,
                                            .rate = t_Desc.SampleRate,
                                            .channels = static_cast<uint8>(AudioMixer::OutputChannels)};
                const uint32 PeriodBytes = static_cast<uint32>(t_Desc.PeriodFrames * FrameBytes);
                const pa_buffer_attr Buffer{.maxlength = ServerDefault,
                                            .tlength = PeriodBytes * 3,
                                            .prebuf = ServerDefault,
                                            .minreq = PeriodBytes,
                                            .fragsize = ServerDefault};
                m_Stream = m_Api.pa_stream_new(m_Context, "Game", &Format, nullptr);
                // No device name: the server picks its default, and moves the stream when that changes
                if (m_Stream == nullptr ||
                    m_Api.pa_stream_connect_playback(
                        m_Stream, nullptr, &Buffer, StreamAdjustLatency, nullptr, nullptr) < 0 ||
                    !WaitFor([this]() { return m_Api.pa_stream_get_state(m_Stream); },
                             StreamReady,
                             StreamFailed,
                             t_Deadline))
                {
                    t_OutError = LastError();
                    return false;
                }
                m_SampleRate = t_Desc.SampleRate;
                return true;
            }

            /** Run the loop until the state is t_Ready. False when it is t_Failed or more, or the time is up. */
            template <class T_GetState>
            bool
            WaitFor(T_GetState&& t_GetState, const int t_Ready, const int t_Failed, const Clock::time_point t_Deadline)
            {
                while (true)
                {
                    const int State = t_GetState();
                    if (State == t_Ready)
                    {
                        return true;
                    }
                    const Clock::time_point Now = Clock::now();
                    if (State >= t_Failed || Now >= t_Deadline ||
                        !Iterate(std::chrono::duration_cast<std::chrono::microseconds>(t_Deadline - Now)))
                    {
                        return false;
                    }
                }
            }

            bool IsStreamReady() const
            {
                return m_Api.pa_context_get_state(m_Context) == ContextReady &&
                       m_Api.pa_stream_get_state(m_Stream) == StreamReady;
            }

            /** Talk to the server one time. Wait up to t_Timeout when there is nothing to do. */
            bool Iterate(const std::chrono::microseconds t_Timeout)
            {
                return m_Api.pa_mainloop_prepare(m_Loop, static_cast<int>(t_Timeout.count())) >= 0 &&
                       m_Api.pa_mainloop_poll(m_Loop) >= 0 && m_Api.pa_mainloop_dispatch(m_Loop) >= 0;
            }

            String LastError() const
            {
                const int Code = m_Api.pa_context_errno(m_Context);
                const char* const Text = Code != 0 ? m_Api.pa_strerror(Code) : nullptr;
                return Text != nullptr ? Text : "the server did not answer";
            }

            const PulseLibrary& m_Library = PulseLibrary::Get();
            const PulseApi& m_Api = m_Library.Api;
            pa_mainloop* m_Loop = nullptr;
            pa_context* m_Context = nullptr;
            pa_stream* m_Stream = nullptr;
            uint32 m_SampleRate = 0;
        };
    } // namespace

    std::unique_ptr<AudioDevice> CreatePulseAudioDevice()
    {
        return std::make_unique<PulseAudioDevice>();
    }
} // namespace Fling

#else

namespace Fling
{
    std::unique_ptr<AudioDevice> CreatePulseAudioDevice()
    {
        return nullptr;
    }
} // namespace Fling

#endif // FLING_LINUX
