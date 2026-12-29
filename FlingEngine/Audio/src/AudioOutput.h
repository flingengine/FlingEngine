#pragma once

#include "AudioEngine.h"
#include "AudioTypes.h"
#include "Backends/AudioDevice.h"
#include "FlingTypes.h"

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
        /** The time between two tries to open a device again. */
        static constexpr std::chrono::milliseconds ReopenInterval{1000};

        /** More than any device buffers. */
        static constexpr std::chrono::milliseconds MaxAhead{500};

        /** Writes in a row that time out before the device counts as gone. */
        static constexpr uint32 MaxTimeouts = 5;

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
        /** Try the real backends in their order. True when one is open. */
        bool OpenReal(bool t_LogErrors);

        bool TryOpen(AudioBackend t_Backend, bool t_LogErrors);

        void OpenNull();

        /**
         * Wait when the device took samples much faster than they play. Some devices never wait (for example an ALSA
         * setup that drops everything), and then the audio thread would use a whole core.
         */
        void KeepRealTime(uint32 t_Frames);

        /** A device is open now: count its samples from here. */
        void RestartClock();

        const AudioBackend m_Wanted;
        const uint32 m_WantedRate;
        const AudioDeviceFactory m_MakeDevice;

        std::unique_ptr<AudioDevice> m_Device;
        AudioBackend m_Backend = AudioBackend::Null;
        uint32 m_Timeouts = 0;

        /** True while a null device stands in for a real one that is gone. */
        bool m_Lost = false;
        std::chrono::steady_clock::time_point m_NextReopen;

        /** When the samples written so far have been played, if the first one was played at once. */
        std::chrono::steady_clock::time_point m_PlayedUntil;
    };
} // namespace Fling
