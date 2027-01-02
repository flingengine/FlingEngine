#include "AudioMixer.h"
#include "MathUtils.h"
#include "Profiler.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <variant>

namespace Fling
{
    namespace
    {
        constexpr float MinPitch = 0.01f;
        constexpr float MaxPitch = 8.0f;

        /** One frame in the 1 / 2^32 units of a place in a clip. */
        constexpr double OneFrame = 4294967296.0;

        /** The most clip frames in one output frame, for a clip at a very high rate. */
        constexpr double MaxStepFrames = 64.0;

        /** A number from outside, made safe: not NaN, not infinite, and in the range. */
        float Safe(const float t_Value, const float t_Low, const float t_High, const float t_Default)
        {
            return std::isfinite(t_Value) ? Math::Clamp(t_Value, t_Low, t_High) : t_Default;
        }

        /** Loud enough for any use, and far from a number that overflows. */
        float SafeGain(const float t_Value)
        {
            return Safe(t_Value, 0.0f, 16.0f, 0.0f);
        }

        StereoGains SafeGains(const StereoGains& t_Gains)
        {
            return {.LeftToLeft = SafeGain(t_Gains.LeftToLeft),
                    .LeftToRight = SafeGain(t_Gains.LeftToRight),
                    .RightToLeft = SafeGain(t_Gains.RightToLeft),
                    .RightToRight = SafeGain(t_Gains.RightToRight)};
        }

        /** What a device can play, also when a sum is too large for a float. */
        float SafeSample(const float t_Value)
        {
            return Safe(t_Value, -1.0f, 1.0f, 0.0f);
        }
    } // namespace

    AudioMixer::AudioMixer(const uint32 t_SampleRate)
    {
        SetSampleRate(t_SampleRate);
        m_Master.Jump({1.0f});
        // Each voice can be released one time, and refused requests are rare
        m_Released.reserve(size_t{AudioVoiceCount} * 2);
    }

    void AudioMixer::SetSampleRate(const uint32 t_SampleRate)
    {
        m_SampleRate = Math::Max(t_SampleRate, 1u);
        m_RampFrames = Math::Max(static_cast<uint32>(static_cast<float>(m_SampleRate) * GainRampSeconds + 0.5f), 1u);
    }

    void AudioMixer::Apply(AudioRequest& t_Request)
    {
        std::visit([this](auto& t_Typed) { Do(t_Typed); }, t_Request);
    }

    AudioMixer::Voice* AudioMixer::Find(const VoiceHandle t_Handle)
    {
        if (t_Handle.Index >= AudioVoiceCount)
        {
            return nullptr;
        }
        Voice& Found = m_Voices[t_Handle.Index];
        return Found.InUse && Found.Generation == t_Handle.Generation ? &Found : nullptr;
    }

    float AudioMixer::FadeStepFor(const float t_Seconds) const
    {
        const float Frames = Safe(t_Seconds, 0.0f, 600.0f, 0.0f) * static_cast<float>(m_SampleRate);
        return Frames > 1.0f ? 1.0f / Frames : 1.0f;
    }

    void AudioMixer::Do(PlayVoiceRequest& t_Request)
    {
        const bool bStreams = t_Request.Clip && t_Request.Clip->GetMode() == AudioLoadMode::Stream;
        if (t_Request.Voice.Index >= AudioVoiceCount || m_Voices[t_Request.Voice.Index].InUse || !t_Request.Clip ||
            !t_Request.Clip->IsLoaded() || bStreams != (t_Request.Stream != nullptr))
        {
            m_Released.push_back({t_Request.Voice, std::move(t_Request.Clip), std::move(t_Request.Stream)});
            return;
        }

        Voice& New = m_Voices[t_Request.Voice.Index];
        New.InUse = true;
        New.Generation = t_Request.Voice.Generation;
        New.Clip = std::move(t_Request.Clip);
        New.Stream = std::move(t_Request.Stream);
        New.Bus = t_Request.Bus;
        New.Loop = t_Request.Loop;
        New.Gains = SafeGains(t_Request.Gains);
        New.Pitch = Safe(t_Request.Pitch, MinPitch, MaxPitch, 1.0f);
        New.Frame = 0;
        New.Fraction = 0;
        New.FadeInSeconds = Safe(t_Request.FadeInSeconds, 0.0f, 600.0f, 0.0f);
        New.FadeStep = FadeStepFor(New.FadeInSeconds);
        New.Fade = New.FadeInSeconds > 0.0f ? 0.0f : 1.0f;
        New.Paused = t_Request.Paused;
        New.Stopping = false;
        New.Started = false;
    }

    void AudioMixer::Do(const StopVoiceRequest& t_Request)
    {
        if (Voice* const Found = Find(t_Request.Voice))
        {
            Found->Stopping = true;
            Found->FadeStep = FadeStepFor(t_Request.FadeSeconds);
        }
    }

    void AudioMixer::Do(const SetVoicePausedRequest& t_Request)
    {
        Voice* const Found = Find(t_Request.Voice);
        if (Found == nullptr || Found->Paused == t_Request.Paused)
        {
            return;
        }
        Found->Paused = t_Request.Paused;
        if (!Found->Stopping)
        {
            Found->FadeStep = FadeStepFor(Found->Started ? t_Request.FadeSeconds : Found->FadeInSeconds);
        }
    }

    void AudioMixer::Do(const SetVoiceGainsRequest& t_Request)
    {
        if (Voice* const Found = Find(t_Request.Voice))
        {
            Found->Gains = SafeGains(t_Request.Gains);
        }
    }

    void AudioMixer::Do(const SetVoicePitchRequest& t_Request)
    {
        if (Voice* const Found = Find(t_Request.Voice))
        {
            Found->Pitch = Safe(t_Request.Pitch, MinPitch, MaxPitch, 1.0f);
        }
    }

    void AudioMixer::Do(const SetBusVolumeRequest& t_Request)
    {
        const size_t Bus = static_cast<size_t>(t_Request.Bus);
        if (Bus < m_BusVolumes.size())
        {
            m_BusVolumes[Bus] = SafeGain(t_Request.Volume);
        }
    }

    void AudioMixer::Render(float* t_Out, const uint32 t_Frames)
    {
        FLING_PROFILE_SCOPE("Audio.Mix");
        const uint32 Samples = t_Frames * AudioOutputChannels;
        std::fill_n(t_Out, Samples, 0.0f);

        uint32 Playing = 0;
        uint32 Streams = 0;
        for (uint32 i = 0; i < AudioVoiceCount; ++i)
        {
            Voice& Current = m_Voices[i];
            if (Current.InUse && !Current.Paused)
            {
                ++Playing;
                Streams += Current.Stream ? 1 : 0;
            }
            if (Current.InUse && !RenderVoice(Current, t_Out, t_Frames))
            {
                Release(Current, i);
            }
        }

        FLING_PROFILE_COUNTER("Audio.VoicesPlaying", Playing);
        FLING_PROFILE_COUNTER("Audio.StreamsPlaying", Streams);

        const float Master = m_BusVolumes[static_cast<size_t>(AudioBus::Master)];
        if (!std::exchange(m_HasRendered, true))
        {
            // Nothing was heard yet: the volume that a run starts with is there from the first sample
            m_Master.Jump({Master});
        }
        m_Master.GoTo({Master}, m_RampFrames);
        for (uint32 i = 0; i < Samples; i += AudioOutputChannels)
        {
            m_Master.Step();
            t_Out[i] = SafeSample(t_Out[i] * m_Master.Value[0]);
            t_Out[i + 1] = SafeSample(t_Out[i + 1] * m_Master.Value[0]);
        }
    }

    bool AudioMixer::RenderVoice(Voice& t_Voice, float* t_Out, const uint32 t_Frames)
    {
        // The Master volume is on the whole mix, not on each voice
        const float Bus = t_Voice.Bus == AudioBus::Master ? 1.0f : m_BusVolumes[static_cast<size_t>(t_Voice.Bus)];
        const std::array<float, 4> Goal{t_Voice.Gains.LeftToLeft * Bus,
                                        t_Voice.Gains.LeftToRight * Bus,
                                        t_Voice.Gains.RightToLeft * Bus,
                                        t_Voice.Gains.RightToRight * Bus};
        if (!t_Voice.Started)
        {
            if (t_Voice.Stopping)
            {
                return false;
            }
            if (t_Voice.Paused)
            {
                return true;
            }
            t_Voice.Ramp.Jump(Goal);
            t_Voice.Started = true;
        }
        t_Voice.Ramp.GoTo(Goal, m_RampFrames);

        const AudioClip& Clip = *t_Voice.Clip;
        const uint32 Channels = Clip.GetFormat().Channels;
        const uint32 Right = Channels - 1;
        const uint64 ClipFrames = Clip.GetFrameCount();
        const float* const Samples = Clip.GetSamples().data();
        const double StepFrames =
            Math::Min(static_cast<double>(t_Voice.Pitch) * static_cast<double>(Clip.GetFormat().SampleRate) /
                          static_cast<double>(m_SampleRate),
                      MaxStepFrames);
        const uint64 Step = static_cast<uint64>(StepFrames * OneFrame + 0.5);

        // Null past the end of the sound
        const auto GetFrame = [&](const uint64 t_Frame) -> const float*
        {
            if (t_Voice.Stream)
            {
                return t_Voice.Stream->GetFrame(t_Frame);
            }
            if (t_Frame < ClipFrames)
            {
                return Samples + static_cast<size_t>(t_Frame) * Channels;
            }
            return t_Voice.Loop ? Samples + static_cast<size_t>(t_Frame % ClipFrames) * Channels : nullptr;
        };

        for (uint32 i = 0; i < t_Frames; ++i)
        {
            // The fade first: a voice that is silent now does not use up a sample of its clip
            if (t_Voice.Paused || t_Voice.Stopping)
            {
                t_Voice.Fade = Math::Max(t_Voice.Fade - t_Voice.FadeStep, 0.0f);
                if (t_Voice.Fade <= 0.0f)
                {
                    return !t_Voice.Stopping;
                }
            }
            else if (t_Voice.Fade < 1.0f)
            {
                t_Voice.Fade = Math::Min(t_Voice.Fade + t_Voice.FadeStep, 1.0f);
            }
            t_Voice.Ramp.Step();

            const float* const Now = GetFrame(t_Voice.Frame);
            if (Now == nullptr)
            {
                return false;
            }
            float SampleLeft = Now[0];
            float SampleRight = Now[Right];
            if (t_Voice.Fraction != 0)
            {
                const float* const Next = GetFrame(t_Voice.Frame + 1);
                const float Part = static_cast<float>(static_cast<double>(t_Voice.Fraction) / OneFrame);
                SampleLeft += ((Next != nullptr ? Next[0] : 0.0f) - SampleLeft) * Part;
                SampleRight += ((Next != nullptr ? Next[Right] : 0.0f) - SampleRight) * Part;
            }

            if (!std::isfinite(SampleLeft + SampleRight))
            {
                // A damaged clip is silent, and must not make the whole mix silent
                SampleLeft = 0.0f;
                SampleRight = 0.0f;
            }

            const std::array<float, 4>& Gain = t_Voice.Ramp.Value;
            float* const Out = t_Out + size_t{i} * AudioOutputChannels;
            Out[0] += (SampleLeft * Gain[0] + SampleRight * Gain[2]) * t_Voice.Fade;
            Out[1] += (SampleLeft * Gain[1] + SampleRight * Gain[3]) * t_Voice.Fade;

            const uint64 Place = uint64{t_Voice.Fraction} + Step;
            t_Voice.Frame += Place >> 32;
            t_Voice.Fraction = static_cast<uint32>(Place & 0xFFFFFFFFu);
        }

        if (!t_Voice.Stream && t_Voice.Loop)
        {
            t_Voice.Frame %= ClipFrames;
        }
        return true;
    }

    void AudioMixer::Release(Voice& t_Voice, const uint32 t_Index)
    {
        m_Released.push_back(
            {VoiceHandle{t_Index, t_Voice.Generation}, std::move(t_Voice.Clip), std::move(t_Voice.Stream)});
        t_Voice.InUse = false;
    }
} // namespace Fling
