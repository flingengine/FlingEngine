#include "AudioOutput.h"
#include "Logger.h"
#include "Platform.h"
#include "Strings/String.h"

#include <array>
#include <utility>

namespace Fling
{
    namespace
    {
        /** The order in which Auto tries the backends of this platform. */
#if FLING_WINDOWS
        constexpr std::array AutoOrder{AudioBackend::Wasapi};
#else
        constexpr std::array AutoOrder{AudioBackend::Pulse, AudioBackend::Alsa};
#endif
    } // namespace

    AudioOutput::AudioOutput(const AudioBackend t_Backend, const uint32 t_SampleRate, AudioDeviceFactory t_MakeDevice)
        : m_Wanted(t_Backend),
          m_WantedRate(t_SampleRate),
          m_MakeDevice(t_MakeDevice ? std::move(t_MakeDevice) : AudioDeviceFactory(&CreatePlatformAudioDevice))
    {
    }

    void AudioOutput::Open()
    {
        m_Lost = false;
        m_Timeouts = 0;
        if (m_Wanted == AudioBackend::Null)
        {
            OpenNull();
            F_LOG_TRACE("Audio: no device (null). The sounds are not heard");
            return;
        }
        if (!OpenReal(true))
        {
            OpenNull();
            F_LOG_WARN("Audio: no device opened. The sounds are not heard");
        }
    }

    bool AudioOutput::OpenReal(const bool t_LogErrors)
    {
        if (m_Wanted != AudioBackend::Auto)
        {
            return TryOpen(m_Wanted, t_LogErrors);
        }
        for (const AudioBackend Backend : AutoOrder)
        {
            if (TryOpen(Backend, t_LogErrors))
            {
                return true;
            }
        }
        return false;
    }

    bool AudioOutput::TryOpen(const AudioBackend t_Backend, const bool t_LogErrors)
    {
        std::unique_ptr<AudioDevice> Device = m_MakeDevice(t_Backend);
        String Error = "this platform does not have it";
        if (Device && Device->Open({.SampleRate = m_WantedRate, .PeriodFrames = PeriodFrames(m_WantedRate)}, Error) &&
            PeriodFrames(Device->GetSampleRate()) > 0)
        {
            m_Device = std::move(Device);
            m_Backend = t_Backend;
            F_LOG_TRACE("Audio: {} at {} Hz", AudioBackendName(t_Backend), m_Device->GetSampleRate());
            return true;
        }
        if (t_LogErrors)
        {
            F_LOG_WARN("Audio: cannot open {}: {}", AudioBackendName(t_Backend), Error);
        }
        return false;
    }

    void AudioOutput::OpenNull()
    {
        String Error;
        m_Device = CreateNullAudioDevice();
        m_Device->Open({.SampleRate = m_WantedRate, .PeriodFrames = PeriodFrames(m_WantedRate)}, Error);
        m_Backend = AudioBackend::Null;
    }

    void AudioOutput::Write(const float* t_Samples, const uint32 t_Frames)
    {
        const AudioWriteResult Result = m_Device->Write(t_Samples, t_Frames);
        m_Timeouts = Result == AudioWriteResult::Timeout ? m_Timeouts + 1 : 0;
        const bool bGone = Result == AudioWriteResult::Lost || m_Timeouts >= MaxTimeouts;
        const auto Now = std::chrono::steady_clock::now();
        if (!bGone && !(m_Lost && Now >= m_NextReopen))
        {
            return;
        }

        if (bGone)
        {
            F_LOG_TRACE("Audio: the {} device is gone or is not the default now. Opening again",
                        AudioBackendName(m_Backend));
            m_Device->Close();
            m_Timeouts = 0;
        }
        // The null device goes on while the real one is tried, so a try that fails is only a late period
        if (OpenReal(false))
        {
            m_Lost = false;
            return;
        }
        if (bGone)
        {
            F_LOG_WARN("Audio: no device now. The sounds are not heard until there is one");
            OpenNull();
        }
        m_Lost = true;
        m_NextReopen = Now + ReopenInterval;
    }

    void AudioOutput::Close()
    {
        if (m_Device)
        {
            m_Device->Close();
            m_Device.reset();
        }
    }
} // namespace Fling
