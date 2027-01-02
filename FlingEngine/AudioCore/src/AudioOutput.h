#pragma once

#include "AudioEngine.h"
#include "AudioTypes.h"
#include "Backends/AudioDevice.h"
#include "FlingTypes.h"
#include "Threading/SleepTimer.h"

#include <chrono>
#include <memory>

namespace Fling
{
    /**
     * The device that the audio thread writes to now: the choice of the backend, and what to do when the device is
     * gone. There is always one that takes samples at the right speed: while the real one is gone, a null device. All
     * calls are on the audio thread.
     */
    class AudioOutput
    {
    public:
        /** The shortest time between two tries to open a device again. */
        static constexpr std::chrono::milliseconds ReopenInterval{1000};

        /**
         * The mixer stands still during a try. The next one comes later each time, up to this many times as long as the
         * try took (or as ReopenInterval, for a device that opens and is gone at once). So trouble that stays cannot
         * take more than a small part of the time, and a server that is slow one time is tried again soon.
         */
        static constexpr int64 MaxBackoff = 20;

        /** How long a lost backend is the only one tried. A server that starts again is not there for a moment. */
        static constexpr std::chrono::seconds SameBackendTime{5};

        /** More than any device buffers. */
        static constexpr std::chrono::milliseconds MaxAhead{500};

        /** Writes in a row that time out before the device counts as gone. A sound server can need a second to start.
         */
        static constexpr uint32 MaxTimeouts = 10;

        /** As MaxBackoff, after a device that took no samples. Lower, because it can work again at any time. */
        static constexpr int64 StuckCostFactor = 5;

        AudioOutput(AudioBackend t_Backend, uint32 t_SampleRate, AudioDeviceFactory t_MakeDevice);

        /** Open the first backend that works. A null device when none does. */
        void Open();

        uint32 GetSampleRate() const { return m_Device->GetSampleRate(); }

        /** The frames of one Write: 10 ms at the rate of the device. */
        uint32 GetPeriodFrames() const { return PeriodFrames(GetSampleRate()); }

        /** Write one period. It takes about the time of a period. The rate can be another one after it. */
        void Write(const float* t_Samples, uint32 t_Frames);

        void Close();

        /** The backend of the open device. */
        AudioBackend GetBackend() const { return m_Backend; }

        static uint32 PeriodFrames(const uint32 t_SampleRate) { return t_SampleRate / 100; }

    private:
        using Clock = std::chrono::steady_clock;

        /**
         * Try the real backends in their order. True when one is open.
         *
         * @param t_Only    The only backend to try, or Auto for all of them
         */
        bool OpenReal(AudioBackend t_Only, bool t_LogErrors);

        AudioOpenResult TryOpen(AudioBackend t_Backend, bool t_LogErrors);

        void OpenNull();

        /** Try to go from the null device to a real one again. */
        void Reopen();

        /** The time to wait after trouble that took t_Cost. Longer in each call. */
        Clock::duration NextWait(Clock::duration t_Cost);

        /**
         * Wait when the device took samples much faster than they play. Some devices never wait (for example an ALSA
         * setup that drops everything), and then the audio thread would use a whole core.
         *
         * @param t_Waited  The device made the frames wait for room, so it keeps the time itself
         */
        void KeepRealTime(uint32 t_Frames, bool t_Waited);

        const AudioBackend m_Wanted;
        const uint32 m_WantedRate;
        const AudioDeviceFactory m_MakeDevice;

        std::unique_ptr<AudioDevice> m_Device;
        AudioBackend m_Backend = AudioBackend::Null;
        SleepTimer m_Sleep;
        uint32 m_Timeouts = 0;

        /** True while a null device stands in for a real one. */
        bool m_WantsReal = false;
        Clock::time_point m_NextReopen;
        Clock::time_point m_OpenedAt;

        /** Goes up with each failed try. A device that stays open for ReopenInterval sets it back to 1. */
        int64 m_Backoff = 1;

        /** The backend that was lost, and until when it is the only one to try. */
        AudioBackend m_LostBackend = AudioBackend::Auto;
        Clock::time_point m_SameBackendUntil;

        /** When the samples written so far have been played, if the first one was played at once. */
        Clock::time_point m_PlayedUntil;
    };
} // namespace Fling
