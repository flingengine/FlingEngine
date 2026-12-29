#pragma once

#include "AudioCueChannel.h"
#include "AudioTypes.h"
#include "Components/Transform.h"
#include "Ecs/Component.h"
#include "Ecs/Entity.h"
#include "FlingTypes.h"
#include "Strings/String.h"

#include <memory>
#include <vector>

// The sound that gameplay asks for. Skills/audio.md shows how to use each type. Nothing here says what is heard now:
// the simulation cannot know that, because it depends on the machine.

namespace Fling
{
    /** A sound at an entity. Saved in level files. */
    struct AudioEmitter
    {
        static constexpr ComponentInfo Component{.Name = "AudioEmitter"};

        /** The sound is at the entity's Transform */
        using Requires = TypeList<Transform>;

        /** Relative to the assets folder. */
        String Clip;
        AudioBus Bus = AudioBus::Effects;
        float Volume = 1.0f;

        /** 2 is twice as fast, and one octave up. */
        float Pitch = 1.0f;

        /** 0: a plain 2D sound. 1: a sound in the world. Between: a mix of the two. */
        float SpatialBlend = 1.0f;

        /** Inside this distance the sound has its full volume. */
        float MinDistance = 1.0f;

        /** At this distance, and past it, the sound is silent. */
        float MaxDistance = 50.0f;
        bool Loop = false;

        /** False stops the sound. True again plays it from the start. */
        bool Playing = true;

        /** True holds the sound. False again lets it go on from the same place. */
        bool Paused = false;

        /**
         * Add 1 to play the sound again from the start. Any other number than before does it. A counter, so a tick that
         * no frame shows does not lose it.
         */
        uint32 PlayCount = 0;
    };

    /** Tag: the ears are at this entity. With none, they are at the camera. With more, the first one counts. */
    struct AudioListener
    {
        static constexpr ComponentInfo Component{.Name = "AudioListener", .Kind = ComponentKind::Tag};
        using Requires = TypeList<Transform>;
    };

    /** Singleton: the music that plays now, in a loop. Another Clip crossfades to it, and an empty one fades out. */
    struct MusicState
    {
        static constexpr ComponentInfo Component{.Name = "MusicState", .Kind = ComponentKind::Singleton};

        /** Relative to the assets folder. */
        String Clip;
        float Volume = 1.0f;

        /** How long the change to this Clip takes. */
        float FadeSeconds = 1.0f;
    };

    /**
     * Singleton: music on top of MusicState, for example for a pause menu. While Clip is set, the music of MusicState
     * holds its place. With an empty Clip it goes on from there. Empty again when play stops.
     */
    struct MusicOverlay
    {
        static constexpr ComponentInfo Component{.Name = "MusicOverlay",
                                                 .Kind = ComponentKind::Singleton,
                                                 .Transient = true,
                                                 .Rollback = RollbackClass::Restore};

        String Clip;
        float Volume = 1.0f;

        /** How long the change between the two takes. */
        float FadeSeconds = 0.3f;
    };

    /**
     * Singleton: the buses that hold their sounds. The sounds go on from their place after it, but one whose
     * AudioEmitter is Paused stays held. All false again when play stops.
     */
    struct AudioPause
    {
        static constexpr ComponentInfo Component{.Name = "AudioPause",
                                                 .Kind = ComponentKind::Singleton,
                                                 .Transient = true,
                                                 .Rollback = RollbackClass::Restore};

        bool Effects = false;
        bool Ui = false;

        /** The overlay too. */
        bool Music = false;
    };

    /**
     * Singleton: how loud gameplay wants each bus, for example from the game's settings menu, or lower music during
     * speech. It multiplies the volumes of the user (RunControls::MasterVolume, and [Audio] in EngineConf.ini). All 1
     * again when play stops. It is not game state: a rollback leaves it alone.
     */
    struct AudioVolume
    {
        static constexpr ComponentInfo Component{.Name = "AudioVolume",
                                                 .Kind = ComponentKind::Singleton,
                                                 .Transient = true,
                                                 .Rollback = RollbackClass::Keep};

        /** Every sound. */
        float Master = 1.0f;
        float Music = 1.0f;
        float Effects = 1.0f;
        float Ui = 1.0f;
    };

    /** Queue: the one-shot sounds of this tick. */
    struct AudioCues
    {
        static constexpr ComponentInfo Component{.Name = "AudioCues", .Kind = ComponentKind::Queue, .Transient = true};

        std::vector<SoundCue> Requests;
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

    /**
     * Singleton of the frame side: what AudioScene needs from the world this frame. It is to AudioScene what
     * RenderSnapshot is to the renderer.
     */
    struct AudioSnapshot
    {
        static constexpr ComponentInfo Component{.Name = "AudioSnapshot",
                                                 .Kind = ComponentKind::Singleton,
                                                 .Domain = ComponentDomain::Presentation,
                                                 .Transient = true};

        struct Item
        {
            Entity Key = Entity::Null;
            AudioEmitter Emitter;

            /** World space, between the two ticks of the frame, as the picture is. */
            glm::vec3 Position{0.0f};
        };

        std::vector<Item> Emitters;

        /** False: the ears are at the camera. */
        bool HasListener = false;
        ListenerPose Listener;
        MusicState Music;
        MusicOverlay Overlay;
        AudioPause Pause;
        AudioVolume Volume;

        /** The latest tick that the frame shows. */
        uint64 Tick = 0;
    };
} // namespace Fling
