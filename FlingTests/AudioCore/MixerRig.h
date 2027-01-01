#pragma once

#include "../Common/AudioTestUtil.h"
#include "AudioMixer.h"
#include "AudioRequest.h"

#include <memory>
#include <utility>
#include <vector>

namespace AudioTest
{
    /** A mixer that gives out its own handles. */
    struct MixerRig
    {
        AudioMixer Mixer{Rate};
        uint32 NextSlot = 0;
        std::vector<ReleasedVoice> Released;

        VoiceHandle Play(PlayVoiceRequest t_Request)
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
} // namespace AudioTest
