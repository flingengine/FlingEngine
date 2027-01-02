#pragma once

#include "AudioClip.h"
#include "AudioStream.h"
#include "AudioTypes.h"
#include "FlingTypes.h"

#include <memory>
#include <variant>

namespace Fling
{
    /** Start a voice. */
    struct PlayVoiceRequest
    {
        VoiceHandle Voice;
        std::shared_ptr<const AudioClip> Clip;

        /** Set for a Stream clip. It uses the bytes of Clip. */
        std::unique_ptr<AudioStream> Stream;

        AudioBus Bus = AudioBus::Effects;
        StereoGains Gains;
        float Pitch = 1.0f;
        bool Loop = false;

        /** Hold the voice at its first sample, until SetVoicePausedRequest. */
        bool Paused = false;

        /** 0 starts at full volume. */
        float FadeInSeconds = 0.0f;
    };

    /** End a voice. */
    struct StopVoiceRequest
    {
        VoiceHandle Voice;
        float FadeSeconds = 0.0f;
    };

    /** Hold a voice where it is, or let it go on from there. */
    struct SetVoicePausedRequest
    {
        VoiceHandle Voice;
        bool Paused = false;
        float FadeSeconds = 0.0f;
    };

    /** Change how loud and where a voice plays. The mixer ramps to the new gains. */
    struct SetVoiceGainsRequest
    {
        VoiceHandle Voice;
        StereoGains Gains;
    };

    struct SetVoicePitchRequest
    {
        VoiceHandle Voice;
        float Pitch = 1.0f;
    };

    struct SetBusVolumeRequest
    {
        AudioBus Bus = AudioBus::Master;
        float Volume = 1.0f;
    };

    /** What the main thread asks the mixer to do. Data only, with no pointer into the world. */
    using AudioRequest = std::variant<PlayVoiceRequest,
                                      StopVoiceRequest,
                                      SetVoicePausedRequest,
                                      SetVoiceGainsRequest,
                                      SetVoicePitchRequest,
                                      SetBusVolumeRequest>;

    /**
     * What the mixer sends back when it is done with a voice. The main thread destroys the clip and the stream, so
     * the audio thread never frees memory.
     */
    struct ReleasedVoice
    {
        VoiceHandle Voice;
        std::shared_ptr<const AudioClip> Clip;
        std::unique_ptr<AudioStream> Stream;
    };
} // namespace Fling
