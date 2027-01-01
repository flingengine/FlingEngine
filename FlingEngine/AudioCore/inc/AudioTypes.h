#pragma once

#include "FlingMath.h"
#include "FlingTypes.h"

namespace Fling
{
    /** A group of sounds with one volume. Every bus goes through Master. */
    enum class AudioBus : uint8
    {
        Master,
        Music,
        Effects,
        Ui,
    };

    inline constexpr uint32 AudioBusCount = 4;

    /** The sounds that can play at the same time. */
    inline constexpr uint32 AudioSoundVoiceCount = 64;

    /** The voices that are kept for music, so that sounds cannot stop a crossfade. */
    inline constexpr uint32 AudioMusicVoiceCount = 4;

    /** The slots of all the voices. The ones of the music come after the ones of the sounds. */
    inline constexpr uint32 AudioVoiceCount = AudioSoundVoiceCount + AudioMusicVoiceCount;

    /** The samples of one output frame: left, then right. */
    inline constexpr uint32 AudioOutputChannels = 2;

    /** The platform API that plays the sound. */
    enum class AudioBackend : uint8
    {
        /** The first one of this platform that opens. Null when there is none. */
        Auto,

        /** Windows. */
        Wasapi,

        /** Linux: a PulseAudio server, or PipeWire through its PulseAudio server. */
        Pulse,

        /** Linux. */
        Alsa,

        /** No device. The sounds play in time, and nobody hears them. */
        Null,
    };

    /** Names a voice of the mixer. The generation changes each time a voice slot is free again, so an old handle does
     * nothing. */
    struct VoiceHandle
    {
        static constexpr uint32 InvalidIndex = 0xFFFFFFFFu;

        uint32 Index = InvalidIndex;
        uint32 Generation = 0;

        bool IsValid() const { return Index != InvalidIndex; }

        friend bool operator==(const VoiceHandle&, const VoiceHandle&) = default;
    };

    /** Where the ears are, in world space. */
    struct ListenerPose
    {
        glm::vec3 Position{0.0f};

        /** With no rotation the listener looks along -Z, and +X is on the right. */
        glm::quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    };

    /**
     * How loud each channel of a clip is in each output channel. A mono clip counts as a clip with the same sound in
     * both channels. The default plays a clip as it is.
     */
    struct StereoGains
    {
        float LeftToLeft = 1.0f;
        float LeftToRight = 0.0f;
        float RightToLeft = 0.0f;
        float RightToRight = 1.0f;

        friend bool operator==(const StereoGains&, const StereoGains&) = default;
    };
} // namespace Fling
