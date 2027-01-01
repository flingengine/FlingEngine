#pragma once

#include "AudioComponents.h"
#include "Ecs/Component.h"
#include "FlingTypes.h"
#include "Threading/ThreadQueue.h"

#include <atomic>
#include <memory>

namespace Fling
{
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

    /** Singleton: the way of the cues to the frame side. Only Audio.SendCues uses it. */
    struct AudioCueLink
    {
        static constexpr ComponentInfo Component{.Name = "AudioCueLink",
                                                 .Kind = ComponentKind::Singleton,
                                                 .Transient = true,
                                                 .Rollback = RollbackClass::Subsystem};

        /** The AudioScene of this world has it too. */
        std::shared_ptr<AudioCueChannel> Channel = std::make_shared<AudioCueChannel>();

        /** The session that plays now. */
        uint64 Session = 0;

        /** The newest tick whose cues went out. A tick that runs again (a rollback) does not send its cues again. */
        uint64 LastTickSent = 0;
    };
} // namespace Fling
