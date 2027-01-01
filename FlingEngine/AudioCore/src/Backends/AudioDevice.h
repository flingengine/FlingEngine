#pragma once

#include "AudioTypes.h"
#include "FlingTypes.h"
#include "Strings/String.h"

#include <chrono>
#include <memory>

namespace Fling
{
    struct AudioDeviceDesc
    {
        /** The rate to ask for. The device can use another one. */
        uint32 SampleRate = 48000;

        /** The frames of each Write at SampleRate. */
        uint32 PeriodFrames = 480;
    };

    enum class AudioOpenResult : uint8
    {
        Ok,

        /** There is no such device. */
        Failed,

        /** A sound server is there and does not answer. Another way to the same server can wait for it with no limit.
         */
        NoAnswer,
    };

    enum class AudioWriteResult : uint8
    {
        /** The device had room for every frame at once. */
        Ok,

        /** The device took every frame, and some had to wait for room. So the device keeps the time. */
        Waited,

        /** The device had no room for WriteTimeout. The frames that it did not take are gone. */
        Timeout,

        /** The device is gone, or another device is the default now. Close it, and open one again. */
        Lost,
    };

    /**
     * The one part of the audio code that is different on each platform: it moves mixed samples (float32, left and
     * right) to the OS. All calls are on the audio thread.
     */
    class AudioDevice
    {
    public:
        /** The longest time that a Write waits. So the audio thread can always stop. */
        static constexpr std::chrono::milliseconds WriteTimeout{200};

        virtual ~AudioDevice() = default;

        /**
         * Open the default output device. It takes about a second at most, when a server does not answer.
         *
         * @param t_OutError    Why it failed
         */
        virtual AudioOpenResult Open(const AudioDeviceDesc& t_Desc, String& t_OutError) = 0;

        /** The rate of the open device. */
        virtual uint32 GetSampleRate() const = 0;

        /** Give the device t_Frames frames. It waits until there is room for them, so it sets the pace of the mixer. */
        virtual AudioWriteResult Write(const float* t_Samples, uint32 t_Frames) = 0;

        virtual void Close() = 0;

    protected:
        AudioDevice() = default;
        AudioDevice(const AudioDevice&) = delete;
        AudioDevice& operator=(const AudioDevice&) = delete;
    };

    /** The device of a backend. Null when this platform does not have it. */
    std::unique_ptr<AudioDevice> CreatePlatformAudioDevice(AudioBackend t_Backend);

    // Each one is in its own file, and returns null on another platform
    std::unique_ptr<AudioDevice> CreateNullAudioDevice();
    std::unique_ptr<AudioDevice> CreateWasapiAudioDevice();
    std::unique_ptr<AudioDevice> CreatePulseAudioDevice();
    std::unique_ptr<AudioDevice> CreateAlsaAudioDevice();
} // namespace Fling
