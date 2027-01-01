#include "AudioOutput.h"
#include "Logger.h"
#include "MathUtils.h"
#include "Platform.h"
#include "Profiler.h"
#include "Strings/String.h"

#include <array>
#include <thread>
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
        m_Timeouts = 0;
        m_Backoff = 1;
        m_LostBackend = AudioBackend::Auto;
        m_WantsReal = m_Wanted != AudioBackend::Null;
        OpenNull();
        if (!m_WantsReal)
        {
            F_LOG_TRACE("Audio: no device (null). The sounds are not heard");
            return;
        }

        const Clock::time_point Start = Clock::now();
        if (!OpenReal(m_Wanted, true))
        {
            const Clock::time_point Now = Clock::now();
            m_NextReopen = Now + NextWait(Now - Start);
            F_LOG_WARN("Audio: no device opened. The sounds are not heard until there is one");
        }
    }

    bool AudioOutput::OpenReal(const AudioBackend t_Only, const bool t_LogErrors)
    {
        FLING_PROFILE_SCOPE("Audio.OpenDevice");
        if (t_Only != AudioBackend::Auto)
        {
            return TryOpen(t_Only, t_LogErrors) == AudioOpenResult::Ok;
        }
        for (const AudioBackend Backend : AutoOrder)
        {
            const AudioOpenResult Result = TryOpen(Backend, t_LogErrors);
            if (Result != AudioOpenResult::Failed)
            {
                // After NoAnswer, the next backend can be another way to the same server
                return Result == AudioOpenResult::Ok;
            }
        }
        return false;
    }

    AudioOpenResult AudioOutput::TryOpen(const AudioBackend t_Backend, const bool t_LogErrors)
    {
        std::unique_ptr<AudioDevice> Device = m_MakeDevice(t_Backend);
        String Error = "this platform does not have it";
        AudioOpenResult Result = AudioOpenResult::Failed;
        if (Device)
        {
            Result = Device->Open({.SampleRate = m_WantedRate, .PeriodFrames = PeriodFrames(m_WantedRate)}, Error);
        }
        if (Result == AudioOpenResult::Ok && PeriodFrames(Device->GetSampleRate()) == 0)
        {
            Error = "its sample rate is too low";
            Result = AudioOpenResult::Failed;
        }
        if (Result == AudioOpenResult::Ok)
        {
            m_Device = std::move(Device);
            m_Backend = t_Backend;
            m_WantsReal = false;
            m_OpenedAt = Clock::now();
            m_PlayedUntil = m_OpenedAt;
            F_LOG_TRACE("Audio: {} at {} Hz", AudioBackendName(t_Backend), m_Device->GetSampleRate());
        }
        else if (t_LogErrors)
        {
            F_LOG_WARN("Audio: cannot open {}: {}", AudioBackendName(t_Backend), Error);
        }
        return Result;
    }

    void AudioOutput::OpenNull()
    {
        String Error;
        m_Device = CreateNullAudioDevice();
        m_Device->Open({.SampleRate = m_WantedRate, .PeriodFrames = PeriodFrames(m_WantedRate)}, Error);
        m_Backend = AudioBackend::Null;
        m_PlayedUntil = Clock::now();
    }

    void AudioOutput::KeepRealTime(const uint32 t_Frames, const bool t_Waited)
    {
        const std::chrono::microseconds Length(uint64{t_Frames} * 1'000'000 / GetSampleRate());
        const Clock::time_point Now = Clock::now();
        if (t_Waited)
        {
            // The device keeps the time. Count from now: its clock is not this clock, and over a long time the
            // difference would add up
            m_PlayedUntil = Now;
            return;
        }
        // After a gap in the sound, count from now too
        m_PlayedUntil = Math::Max(m_PlayedUntil, Now) + Length;
        if (m_PlayedUntil - Now > MaxAhead)
        {
            std::this_thread::sleep_until(m_PlayedUntil - MaxAhead);
        }
    }

    void AudioOutput::Write(const float* t_Samples, const uint32 t_Frames)
    {
        const Clock::time_point Start = Clock::now();
        const AudioWriteResult Result = m_Device->Write(t_Samples, t_Frames);
        const Clock::time_point Now = Clock::now();
        m_Timeouts = Result == AudioWriteResult::Timeout ? m_Timeouts + 1 : 0;
        const bool bStuck = m_Timeouts >= MaxTimeouts;
        if (Result != AudioWriteResult::Lost && !bStuck)
        {
            if (m_WantsReal && Now >= m_NextReopen)
            {
                Reopen();
            }
            else if (Result != AudioWriteResult::Timeout)
            {
                KeepRealTime(t_Frames, Result == AudioWriteResult::Waited);
            }
            return;
        }

        const bool bWorked = Now - m_OpenedAt >= ReopenInterval;
        if (bWorked)
        {
            m_Backoff = 1;
        }
        const bool bFirstTrouble = m_Backoff == 1;
        if (bFirstTrouble)
        {
            F_LOG_TRACE("Audio: the {} device {}. Opening again",
                        AudioBackendName(m_Backend),
                        bStuck ? "takes no samples" : "is gone or is not the default now");
        }
        m_LostBackend = m_Backend;
        m_SameBackendUntil = Now + SameBackendTime;
        m_Device->Close();
        m_Timeouts = 0;
        OpenNull();
        m_WantsReal = true;
        if (bStuck)
        {
            // It can open again and still take nothing, and each time costs this much
            m_NextReopen = Now + (Now - Start) * MaxTimeouts * StuckCostFactor;
        }
        else if (!bWorked)
        {
            // It opens, and is gone at once
            m_NextReopen = Now + NextWait(ReopenInterval);
        }
        else
        {
            Reopen();
        }
        if (m_WantsReal && bFirstTrouble)
        {
            F_LOG_WARN("Audio: no device now. The sounds are not heard until there is one");
        }
    }

    void AudioOutput::Reopen()
    {
        const Clock::time_point Start = Clock::now();
        const bool bSameOnly = m_LostBackend != AudioBackend::Auto && Start < m_SameBackendUntil;
        if (!OpenReal(bSameOnly ? m_LostBackend : m_Wanted, false))
        {
            const Clock::time_point Now = Clock::now();
            m_NextReopen = Now + NextWait(Now - Start);
        }
    }

    AudioOutput::Clock::duration AudioOutput::NextWait(const Clock::duration t_Cost)
    {
        const Clock::duration Wait = Math::Max<Clock::duration>(ReopenInterval, t_Cost * m_Backoff);
        m_Backoff = Math::Min(m_Backoff * 2, MaxBackoff);
        return Wait;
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
