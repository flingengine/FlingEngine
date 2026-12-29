#pragma once

#include "AudioClip.h"
#include "AudioMixer.h"
#include "AudioRequest.h"
#include "FlingTypes.h"
#include "MathUtils.h"

#include <cmath>
#include <memory>
#include <vector>

// Clips and small measures that the audio tests share.

namespace AudioTest
{
    using namespace Fling;

    constexpr uint32 Rate = 48000;

    inline std::shared_ptr<AudioClip>
    MakeClip(std::vector<float> t_Samples, const uint32 t_Channels = 1, const uint32 t_Rate = Rate)
    {
        return std::make_shared<AudioClip>(
            AssetPath("Test/Clip"), AudioFormat{.SampleRate = t_Rate, .Channels = t_Channels}, std::move(t_Samples));
    }

    /** A mono sine. It starts at 0. */
    inline std::shared_ptr<AudioClip>
    MakeSine(const float t_Seconds, const float t_Frequency = 440.0f, const uint32 t_Rate = Rate)
    {
        std::vector<float> Samples(static_cast<size_t>(t_Seconds * static_cast<float>(t_Rate)));
        for (size_t i = 0; i < Samples.size(); ++i)
        {
            Samples[i] = static_cast<float>(
                0.5 * std::sin(6.283185307179586 * t_Frequency * static_cast<double>(i) / static_cast<double>(t_Rate)));
        }
        return MakeClip(std::move(Samples), 1, t_Rate);
    }

    /** A mono clip with the same value in each sample. */
    inline std::shared_ptr<AudioClip> MakeConstant(const uint32 t_Frames, const float t_Value = 0.5f)
    {
        return MakeClip(std::vector<float>(t_Frames, t_Value));
    }

    /** A mono clip whose sample i is (i + 1) * t_Step, so the output tells which sample it is. */
    inline std::shared_ptr<AudioClip> MakeCounter(const uint32 t_Frames, const float t_Step = 1.0f / 65536.0f)
    {
        std::vector<float> Samples(t_Frames);
        for (uint32 i = 0; i < t_Frames; ++i)
        {
            Samples[i] = static_cast<float>(i + 1) * t_Step;
        }
        return MakeClip(std::move(Samples));
    }

    /** A mixer that gives out its own handles. */
    struct MixerRig
    {
        AudioMixer Mixer{Rate};
        uint32 NextSlot = 0;
        std::vector<ReleasedVoice> Released;

        VoiceHandle Play(PlayVoice t_Request)
        {
            t_Request.Voice = VoiceHandle{NextSlot++, 1};
            if (t_Request.Clip && t_Request.Clip->GetMode() == AudioLoadMode::Stream)
            {
                t_Request.Stream = std::make_unique<AudioStream>(t_Request.Clip, t_Request.Loop);
            }
            const VoiceHandle Voice = t_Request.Voice;
            Send(std::move(t_Request));
            return Voice;
        }

        void Send(AudioRequest t_Request) { Mixer.Apply(t_Request); }

        std::vector<float> Render(const uint32 t_Frames)
        {
            std::vector<float> Out(size_t{t_Frames} * 2);
            Mixer.Render(Out.data(), t_Frames);
            Mixer.TakeReleased([this](ReleasedVoice&& t_Voice) { Released.push_back(std::move(t_Voice)); });
            return Out;
        }
    };

    /** One output channel: 0 is left, 1 is right. */
    inline std::vector<float> Channel(const std::vector<float>& t_Stereo, const uint32 t_Channel)
    {
        std::vector<float> Out(t_Stereo.size() / 2);
        for (size_t i = 0; i < Out.size(); ++i)
        {
            Out[i] = t_Stereo[i * 2 + t_Channel];
        }
        return Out;
    }

    inline float Peak(const std::vector<float>& t_Samples)
    {
        float Highest = 0.0f;
        for (const float Sample : t_Samples)
        {
            Highest = Math::Max(Highest, std::abs(Sample));
        }
        return Highest;
    }

    /** The largest change from one sample to the next. A click is a large step. */
    inline float LargestStep(const std::vector<float>& t_Samples, const float t_Before = 0.0f)
    {
        float Largest = 0.0f;
        float Last = t_Before;
        for (const float Sample : t_Samples)
        {
            Largest = Math::Max(Largest, std::abs(Sample - Last));
            Last = Sample;
        }
        return Largest;
    }
} // namespace AudioTest
