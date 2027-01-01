#pragma once

#include "AudioComponents.h"
#include "AudioCueChannel.h"
#include "AudioEngine.h"
#include "AudioGameAPI.h"
#include "AudioSnapshot.h"
#include "AudioTypes.h"
#include "Ecs/Entity.h"
#include "FlingTypes.h"
#include "Strings/String.h"

#include <array>
#include <memory>
#include <unordered_map>
#include <vector>

namespace Fling
{
    /**
     * Turns what the world wants to be heard into voices of an AudioEngine. Once each frame it compares the
     * AudioSnapshot with the voices that play, and starts, stops and moves them. It is the frame side of the audio, as
     * the renderer is the frame side of the meshes: it reads the world and never writes to it.
     *
     * It loads the clips: the one of an emitter when the emitter appears, and the one of a cue when the cue plays. To
     * load the clip of a cue before that, call AudioClip::Load in Game::Init.
     *
     * Main thread only.
     */
    class AUDIOGAME_API AudioScene
    {
    public:
        /** How long a sound takes to stop, to hold and to go on. Short, but with no click. */
        static constexpr float FadeSeconds = 0.01f;

        /** The most cues that wait for a paused bus. More cannot play at the same time anyway. */
        static constexpr uint32 MaxHeldCues = AudioSoundVoiceCount;

        /**
         * @param t_Engine  It must be started, and it must outlive the scene
         * @param t_Cues    The channel of the world (AudioCueLink)
         */
        AudioScene(AudioEngine& t_Engine, std::shared_ptr<AudioCueChannel> t_Cues);

        /** Stops the voices of the scene. */
        ~AudioScene();

        AudioScene(const AudioScene&) = delete;
        AudioScene& operator=(const AudioScene&) = delete;

        /**
         * Make the voices agree with this frame. Call it one time each frame, after World::Update.
         *
         * @param t_Camera  Where the ears are when no entity has an AudioListener
         */
        void Update(const AudioSnapshot& t_Snapshot, const ListenerPose& t_Camera);

        /**
         * The volume that the user wants for a bus, from 0 to 1. The gameplay volume (AudioVolume) multiplies it. From
         * the next Update.
         */
        void SetVolume(AudioBus t_Bus, float t_Volume);

        /** Hold every sound, for a tool that pauses the ticks (World::PauseTicks). From the next Update. */
        void SetHeld(bool t_Held) { m_Held = t_Held; }

    private:
        /** A voice, and what the mixer was told about it, so that only changes go to the mixer. */
        struct Voice
        {
            VoiceHandle Handle;
            StereoGains Gains;
            float Pitch = 1.0f;
            bool Paused = false;
        };

        struct EmitterVoice
        {
            /** The emitter's values that need another voice when they change. */
            String Clip;
            AudioBus Bus = AudioBus::Effects;
            bool Loop = false;
            uint32 RestartCount = 0;

            /** The file at Clip. It loads before the emitter is in range, so that it does not load in the middle of
             * play. */
            std::shared_ptr<AudioClip> Loaded;

            /** The sound started, or it cannot start. It can be at its end now. */
            bool Started = false;
            Voice Playing;

            /** The last frame that had the emitter. */
            uint64 Frame = 0;
        };

        struct CueVoice
        {
            AudioCue Cue;
            Voice Playing;
        };

        struct LeavingVoice
        {
            VoiceHandle Handle;

            /** The time of its whole fade. */
            float Fade = 0.0f;
        };

        struct MusicTrack
        {
            String Clip;
            bool Started = false;
            Voice Playing;

            /** The voices of clips before this one, which fade out. */
            std::vector<LeavingVoice> Leaving;
        };

        void UpdateVolumes(const AudioVolume& t_Gameplay);
        void UpdateEmitters(const AudioSnapshot& t_Snapshot);
        void UpdateEmitter(EmitterVoice& t_Voice, const AudioEmitter& t_Emitter, const glm::vec3& t_Position);
        void UpdateCues(uint64 t_ShownTick);
        void UpdateMusic(const AudioSnapshot& t_Snapshot);
        void UpdateTrack(
            MusicTrack& t_Track, StringView t_Clip, float t_Volume, float t_Fade, bool t_Paused, float t_PauseFade);

        /** Make the voices that fade out do it in t_Fade, if that is shorter. */
        void EndLeaving(MusicTrack& t_Track, float t_Fade);

        /** End every voice, and forget every cue. */
        void StopAll();

        /** Start a voice. False when none is free. */
        bool Start(Voice& t_Voice, const VoiceDesc& t_Desc);
        void Stop(Voice& t_Voice, float t_Fade);
        void Follow(Voice& t_Voice, const StereoGains& t_Gains, float t_Pitch);
        void Hold(Voice& t_Voice, bool t_Paused, float t_Fade);

        bool IsHeld(AudioBus t_Bus) const;

        AudioEngine& m_Engine;
        std::shared_ptr<AudioCueChannel> m_Channel;

        /** The play session that the voices are from. */
        uint64 m_Session = 0;
        uint64 m_Frame = 0;
        ListenerPose m_Listener;
        AudioPause m_Pause;
        bool m_Held = false;

        std::array<float, AudioBusCount> m_UserVolumes{1.0f, 1.0f, 1.0f, 1.0f};

        /** What the mixer was told. */
        std::array<float, AudioBusCount> m_SentVolumes{1.0f, 1.0f, 1.0f, 1.0f};

        std::unordered_map<Entity, EmitterVoice> m_Emitters;
        std::vector<CueVoice> m_Cues;

        /** Cues whose tick is not shown yet, or whose bus is paused. In the order that they came. */
        std::vector<StampedCue> m_Waiting;

        MusicTrack m_Music;
        MusicTrack m_Overlay;
        bool m_HadOverlay = false;

        int64 m_NextNoVoiceWarningNs = 0;
    };
} // namespace Fling
