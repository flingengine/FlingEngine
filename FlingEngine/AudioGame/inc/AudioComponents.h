#pragma once

#include "AudioTypes.h"
#include "Components/Transform.h"
#include "Ecs/Component.h"
#include "FlingMath.h"
#include "FlingTypes.h"
#include "Strings/String.h"

#include <optional>
#include <vector>

// The sound that gameplay asks for. Skills/audio.md shows how to use each type. Nothing here says what is heard now:
// the simulation cannot know that, because it depends on the machine.

namespace Fling
{
    /** What gameplay wants a sound to do. It is not what is heard: a sound that is at its end is still Playing. */
    enum class AudioState : uint8
    {
        Playing,

        /** The sound holds its place. Playing lets it go on from there. */
        Paused,

        /** Playing starts the sound from the beginning. */
        Stopped,
    };

    /** A sound at an entity. Saved in level files. */
    struct AudioEmitter
    {
        static constexpr ComponentInfo Component{.Name = "AudioEmitter"};

        /** The sound is at the entity's Transform */
        using Requires = TypeList<Transform>;

        /** Relative to the assets folder. */
        String Clip;

        /** Not Master: that one has no pause of its own. */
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

        AudioState State = AudioState::Playing;

        /**
         * Add 1 to play the sound again from the start. Use this and not Stopped and then Playing: a frame does not
         * show each tick, so it can miss a State that is there for a short time. It does nothing while Stopped.
         */
        uint32 RestartCount = 0;
    };

    /** Tag: the ears are at this entity. With none, they are at the camera. With more, the first one counts. */
    struct AudioListener
    {
        static constexpr ComponentInfo Component{.Name = "AudioListener", .Kind = ComponentKind::Tag};
        using Requires = TypeList<Transform>;
    };

    /** Singleton: the music of the game, in a loop. Another Clip crossfades to it, and an empty one fades out. */
    struct BackgroundMusic
    {
        static constexpr ComponentInfo Component{.Name = "BackgroundMusic", .Kind = ComponentKind::Singleton};

        /** Relative to the assets folder. */
        String Clip;
        float Volume = 1.0f;

        /** How long the change to this Clip takes. */
        float FadeSeconds = 1.0f;
    };

    /**
     * Singleton: music on top of BackgroundMusic, for example for a pause menu. While Clip is set, the music of
     * BackgroundMusic holds its place. With an empty Clip it goes on from there. Empty again when play stops.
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
     * Singleton: how loud gameplay wants each bus. It multiplies the volumes of the user (RunControls::MasterVolume,
     * and [Audio] in EngineConf.ini). All 1 again when play stops.
     *
     * One system of the game owns it, and sets the whole value in each tick from the game's own state. For example: the
     * volume of the settings menu times the level of the music during speech. Do not add to it or read it: it is not
     * game state, so a rollback leaves it alone.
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

    /** A sound that plays one time. It has no entity, so it stays where it started. */
    struct AudioCue
    {
        /** Relative to the assets folder. */
        String Clip;

        /** Where the sound is, in world space. Empty: a plain 2D sound, such as a menu click. */
        std::optional<glm::vec3> Position = std::nullopt;

        /** Not Master: that one has no pause of its own. */
        AudioBus Bus = AudioBus::Effects;
        float Volume = 1.0f;
        float Pitch = 1.0f;

        /** With a Position: as in AudioEmitter. */
        float MinDistance = 1.0f;
        float MaxDistance = 50.0f;
    };

    /** Queue: the one-shot sounds of this tick. */
    struct AudioCues
    {
        static constexpr ComponentInfo Component{.Name = "AudioCues", .Kind = ComponentKind::Queue, .Transient = true};

        std::vector<AudioCue> Requests;
    };
} // namespace Fling
