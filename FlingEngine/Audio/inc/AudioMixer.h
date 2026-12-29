#pragma once

#include "AudioRequest.h"
#include "AudioTypes.h"
#include "FlingTypes.h"

#include <array>
#include <memory>
#include <utility>
#include <vector>

namespace Fling
{
    /**
     * Mixes voices to float32 stereo. It is only arithmetic: it knows no device, no thread and no entity. The same
     * requests give the same samples, however the frames are split into Render calls between them.
     *
     * Requests take effect at the start of the next Render. Render does not take memory from the heap, and does not
     * free any: a voice that ends goes to TakeReleased.
     */
    class AudioMixer
    {
    public:
        /** The voices for sounds. */
        static constexpr uint32 SoundVoiceCount = 64;

        /** The voices for music, so that sounds cannot stop a crossfade. Their slots come after the sound voices. */
        static constexpr uint32 MusicVoiceCount = 4;

        static constexpr uint32 VoiceCount = SoundVoiceCount + MusicVoiceCount;

        static constexpr uint32 OutputChannels = 2;

        /** How long a change of gain takes. Long enough to not click, and to smooth changes at the frame rate. */
        static constexpr float GainRampSeconds = 0.01f;

        explicit AudioMixer(uint32 t_SampleRate = 48000);

        /** Change the output rate, for another device. The voices go on from their place. */
        void SetSampleRate(uint32 t_SampleRate);

        uint32 GetSampleRate() const { return m_SampleRate; }

        /** Do a request. It moves the clip and the stream out of a PlayVoice. */
        void Apply(AudioRequest& t_Request);

        /** Write the next t_Frames frames (left, right) to t_Out. Each sample is from -1 to 1. */
        void Render(float* t_Out, uint32 t_Frames);

        /** Call t_Fn(ReleasedVoice&&) for each voice that ended, and each request to play that was refused. */
        template <typename T_Fn>
        void TakeReleased(T_Fn&& t_Fn)
        {
            for (ReleasedVoice& Released : m_Released)
            {
                t_Fn(std::move(Released));
            }
            m_Released.clear();
        }

    private:
        /** N gains that go to their goal in a straight line. */
        template <uint32 N>
        struct GainRamp
        {
            std::array<float, N> Value{};
            std::array<float, N> Goal{};
            uint32 FramesLeft = 0;

            void Jump(const std::array<float, N>& t_Goal)
            {
                Value = t_Goal;
                Goal = t_Goal;
                FramesLeft = 0;
            }

            void GoTo(const std::array<float, N>& t_Goal, const uint32 t_Frames)
            {
                if (Goal != t_Goal)
                {
                    Goal = t_Goal;
                    FramesLeft = t_Frames;
                }
            }

            void Step()
            {
                if (FramesLeft == 0)
                {
                    return;
                }
                if (FramesLeft == 1)
                {
                    Value = Goal;
                }
                else
                {
                    const float Part = 1.0f / static_cast<float>(FramesLeft);
                    for (uint32 i = 0; i < N; ++i)
                    {
                        Value[i] += (Goal[i] - Value[i]) * Part;
                    }
                }
                --FramesLeft;
            }
        };

        struct Voice
        {
            bool InUse = false;
            uint32 Generation = 0;
            std::shared_ptr<const AudioClip> Clip;
            std::unique_ptr<AudioStream> Stream;
            AudioBus Bus = AudioBus::Effects;
            bool Loop = false;
            StereoGains Gains;
            float Pitch = 1.0f;

            /** Gains with the bus volume in them. */
            GainRamp<4> Ramp;

            /** The place in the clip: a whole frame, and the part of a frame in 1 / 2^32. */
            uint64 Frame = 0;
            uint32 Fraction = 0;

            /** The fade of start, stop, pause and resume: from 0 to 1. */
            float Fade = 1.0f;
            float FadeStep = 0.0f;
            float FadeInSeconds = 0.0f;
            bool Paused = false;
            bool Stopping = false;

            /** True after the first sample. Before it, a resume does not fade in: the start of the sound stays sharp.
             */
            bool Started = false;
        };

        void Do(PlayVoice& t_Request);
        void Do(const StopVoice& t_Request);
        void Do(const SetVoicePaused& t_Request);
        void Do(const SetVoiceGains& t_Request);
        void Do(const SetBusVolume& t_Request);

        /** The voice of a handle, or null when the handle is old. */
        Voice* Find(VoiceHandle t_Handle);

        /** The change of a fade in one frame, for a whole fade from 0 to 1 in t_Seconds. */
        float FadeStepFor(float t_Seconds) const;

        /** Add t_Frames frames of a voice to t_Out. False when the voice is done. */
        bool RenderVoice(Voice& t_Voice, float* t_Out, uint32 t_Frames);

        void Release(Voice& t_Voice, uint32 t_Index);

        uint32 m_SampleRate = 48000;
        uint32 m_RampFrames = 480;
        std::array<Voice, VoiceCount> m_Voices;
        std::array<float, AudioBusCount> m_BusVolumes{1.0f, 1.0f, 1.0f, 1.0f};
        GainRamp<1> m_Master;
        bool m_HasRendered = false;
        std::vector<ReleasedVoice> m_Released;
    };
} // namespace Fling
