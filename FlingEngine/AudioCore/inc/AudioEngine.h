#pragma once

#include "AudioClip.h"
#include "AudioCoreAPI.h"
#include "AudioTypes.h"
#include "FlingTypes.h"
#include "Strings/String.h"

#include <array>
#include <functional>
#include <memory>
#include <span>

namespace Fling
{
    class AudioDevice;
    class Thread;

    /** Makes a device that is not open yet. Null when the platform does not have the backend. */
    using AudioDeviceFactory = std::function<std::unique_ptr<AudioDevice>(AudioBackend)>;

    struct AudioEngineDesc
    {
        AudioBackend Backend = AudioBackend::Auto;

        /**
         * True: an audio thread mixes, and writes to a device. False: there is no thread and no device, and the caller
         * takes the samples with RenderOffline. For headless runs and tests.
         */
        bool Threaded = true;

        /** The rate to ask the device for, and the rate of RenderOffline. */
        uint32 SampleRate = 48000;

        /** For tests: other devices than the ones of the platform. */
        AudioDeviceFactory MakeDevice;
    };

    /** What PlayVoice starts. */
    struct VoiceDesc
    {
        /** It must be loaded. */
        std::shared_ptr<const AudioClip> Clip;
        AudioBus Bus = AudioBus::Effects;
        StereoGains Gains;

        /** From 0.01 to 8. 2 is twice as fast, and one octave up. */
        float Pitch = 1.0f;
        bool Loop = false;
        bool Paused = false;
        float FadeInSeconds = 0.0f;

        /**
         * True: use one of the voices that are kept for music, so that sounds cannot take the voice of a song. This is
         * apart from Bus, which says only how loud the voice is.
         */
        bool UseMusicVoices = false;
    };

    /**
     * Plays clips: it owns the mixer, the device and the audio thread. It knows nothing about entities.
     *
     * One thread, the main thread, makes every call. The calls send requests to the audio thread and never wait for it.
     * The voices are given out here, so a handle is ready at once.
     */
    class AUDIOCORE_API AudioEngine
    {
    public:
        AudioEngine();

        /** Stops first. */
        ~AudioEngine();

        AudioEngine(const AudioEngine&) = delete;
        AudioEngine& operator=(const AudioEngine&) = delete;

        /**
         * Start the thread and open the device. When no device opens, the null device plays, so this fails only when
         * the thread cannot start. The engine is then offline, as with Threaded = false.
         */
        bool Start(const AudioEngineDesc& t_Desc);

        /** End the thread, close the device, and free every voice. A second call does nothing. */
        void Stop();

        /** True while an audio thread runs. False: somebody must take the samples (AudioOfflineRenderer). */
        bool IsThreaded() const { return m_Thread != nullptr; }

        /** The output rate of an offline engine. */
        uint32 GetOfflineSampleRate() const { return m_SampleRate; }

        /**
         * Start a voice.
         *
         * @return A handle that is not valid when every voice is in use, or the clip is not loaded
         */
        VoiceHandle PlayVoice(const VoiceDesc& t_Desc);

        /** Fade a voice out and end it. The voice is in use until it is silent. */
        void StopVoice(VoiceHandle t_Voice, float t_FadeSeconds);

        /** Hold a voice where it is, or let it go on from there. */
        void SetVoicePaused(VoiceHandle t_Voice, bool t_Paused, float t_FadeSeconds);

        void SetVoiceGains(VoiceHandle t_Voice, const StereoGains& t_Gains);

        /** As VoiceDesc::Pitch. */
        void SetVoicePitch(VoiceHandle t_Voice, float t_Pitch);

        void SetBusVolume(AudioBus t_Bus, float t_Volume);

        /** Take back the voices that ended since the last call. Call it one time each frame. */
        void CollectEnded();

        /** True until CollectEnded sees that the voice ended. */
        bool IsActive(VoiceHandle t_Voice) const;

        uint32 GetActiveVoiceCount() const;

        /** Offline only: do the requests, and mix the next samples (left, right) into t_Out. */
        void RenderOffline(std::span<float> t_Out);

    private:
        /** What the two threads share: the queues, and the mixer, which belongs to the audio thread while there is one.
         */
        struct Shared;

        class AudioThread;

        struct Slot
        {
            uint32 Generation = 1;
            bool InUse = false;
        };

        /** Do the waiting requests, then mix. On the audio thread, or on the caller when there is none. */
        static void RenderBlock(Shared& t_Shared, float* t_Out, uint32 t_Frames);

        std::unique_ptr<Shared> m_Shared;
        std::shared_ptr<Thread> m_Thread;
        std::array<Slot, AudioVoiceCount> m_Slots;
        uint32 m_SampleRate = 48000;
    };

    /** "auto", "wasapi", "pulse", "alsa" or "null", for settings and logs. */
    AUDIOCORE_API const char* AudioBackendName(AudioBackend t_Backend);

    /** Read a name of AudioBackendName. False when it is not one. */
    AUDIOCORE_API bool ParseAudioBackend(StringView t_Name, AudioBackend& t_Out);
} // namespace Fling
