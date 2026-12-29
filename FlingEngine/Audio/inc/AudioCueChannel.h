#pragma once

#include "AudioTypes.h"
#include "FlingMath.h"
#include "FlingTypes.h"
#include "Strings/String.h"
#include "Threading/ThreadQueue.h"

#include <atomic>

namespace Fling
{
    /** A sound that plays one time. It has no entity, so it stays where it started. */
    struct SoundCue
    {
        /** Relative to the assets folder. */
        String Clip;
        AudioBus Bus = AudioBus::Effects;
        float Volume = 1.0f;
        float Pitch = 1.0f;

        /** 0: a plain 2D sound, such as a menu click. 1: a sound at Position. */
        float SpatialBlend = 1.0f;
        float MinDistance = 1.0f;
        float MaxDistance = 50.0f;
        glm::vec3 Position{0.0f};
    };

    /** A cue on its way to the frame side. */
    struct StampedCue
    {
        /** The play session that sent it. Ticks start at 1 again in each session. */
        uint64 Session = 0;

        /** The tick that sent it. It plays when the frame side shows this tick. */
        uint64 Tick = 0;
        SoundCue Cue;
    };

    /**
     * Takes the one-shot sounds of a world from the thread that runs the ticks to the frame side. It is a queue, so no
     * cue is lost when the frame side skips a tick. Nothing goes the other way.
     */
    struct AudioCueChannel
    {
        ThreadQueue<StampedCue> Cues;

        /** Goes up each time play starts or stops. Audio.SendCues writes it, on the main thread. */
        std::atomic<uint64> Session{0};

        /** True while the world plays. In Edit nothing is heard. */
        std::atomic<bool> Playing{false};
    };
} // namespace Fling
