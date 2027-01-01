#include "AudioEngine.h"
#include "AudioMixer.h"
#include "AudioOutput.h"
#include "AudioRequest.h"
#include "Logger.h"
#include "Profiler.h"
#include "Threading/Runnable.h"
#include "Threading/Thread.h"
#include "Threading/ThreadQueue.h"

#include <atomic>
#include <cassert>
#include <utility>
#include <vector>

namespace Fling
{
    struct AudioEngine::Shared
    {
        ThreadQueue<AudioRequest> Requests;
        ThreadQueue<ReleasedVoice> Released;
        AudioMixer Mixer;

        Shared()
        {
            // The audio thread pushes here. A slot is used again only after its voice came back, so there are never
            // more
            Released.Reserve(AudioVoiceCount);
        }
    };

    /**
     * The audio thread: do the requests, mix one period, write it. The write waits for the device, so the loop has the
     * speed of the device. It touches no world, no component and no resource manager.
     */
    class AudioEngine::AudioThread final : public Runnable
    {
    public:
        AudioThread(Shared& t_Shared, const AudioEngineDesc& t_Desc)
            : m_Shared(t_Shared), m_Output(t_Desc.Backend, t_Desc.SampleRate, t_Desc.MakeDevice)
        {
        }

        uint32 Run() override
        {
            // Not in Init: Thread::Create waits for that, and a sound server can take a second to answer
            m_Output.Open();
            std::vector<float> Period;
            while (!m_Stop.load(std::memory_order_acquire))
            {
                // Another device can have another rate
                if (m_Shared.Mixer.GetSampleRate() != m_Output.GetSampleRate() || Period.empty())
                {
                    m_Shared.Mixer.SetSampleRate(m_Output.GetSampleRate());
                    Period.resize(size_t{m_Output.GetPeriodFrames()} * AudioOutputChannels);
                }
                const uint32 Frames = static_cast<uint32>(Period.size()) / AudioOutputChannels;
                RenderBlock(m_Shared, Period.data(), Frames);
                // Nearly all of this is the wait for the device. The work is in Audio.Block
                FLING_PROFILE_SCOPE("Audio.DeviceWait");
                m_Output.Write(Period.data(), Frames);
            }
            return 0;
        }

        void Stop() override { m_Stop.store(true, std::memory_order_release); }

        void Exit() override { m_Output.Close(); }

    private:
        Shared& m_Shared;
        AudioOutput m_Output;
        std::atomic<bool> m_Stop{false};
    };

    AudioEngine::AudioEngine() : m_Shared(std::make_unique<Shared>())
    {
    }

    AudioEngine::~AudioEngine()
    {
        Stop();
    }

    bool AudioEngine::Start(const AudioEngineDesc& t_Desc)
    {
        Stop();
        m_SampleRate = t_Desc.SampleRate;
        m_Shared->Mixer.SetSampleRate(m_SampleRate);
        if (!t_Desc.Threaded)
        {
            return true;
        }

        ThreadDesc Desc;
        Desc.Name = "Audio Thread";
        Desc.Priority = ThreadPriority::TimeCritical;
        m_Thread = Thread::Create(std::make_shared<AudioThread>(*m_Shared, t_Desc), std::move(Desc));
        if (!m_Thread)
        {
            F_LOG_ERROR("Audio: the audio thread did not start. The sounds are not heard");
            return false;
        }
        return true;
    }

    void AudioEngine::Stop()
    {
        if (m_Thread)
        {
            m_Thread->Kill();
            m_Thread.reset();
        }
        // The voices, and the requests that nobody did, end here with their clips
        m_Shared = std::make_unique<Shared>();
        for (Slot& Each : m_Slots)
        {
            Each.InUse = false;
            ++Each.Generation;
        }
    }

    VoiceHandle AudioEngine::PlayVoice(const VoiceDesc& t_Desc)
    {
        if (!t_Desc.Clip || !t_Desc.Clip->IsLoaded())
        {
            return {};
        }
        const uint32 First = t_Desc.UseMusicVoices ? AudioSoundVoiceCount : 0;
        const uint32 Last = t_Desc.UseMusicVoices ? AudioVoiceCount : AudioSoundVoiceCount;
        for (uint32 i = First; i < Last; ++i)
        {
            if (m_Slots[i].InUse)
            {
                continue;
            }
            m_Slots[i].InUse = true;
            const VoiceHandle Voice{i, m_Slots[i].Generation};

            PlayVoiceRequest Request;
            Request.Voice = Voice;
            Request.Clip = t_Desc.Clip;
            if (t_Desc.Clip->GetMode() == AudioLoadMode::Stream)
            {
                Request.Stream = std::make_unique<AudioStream>(t_Desc.Clip, t_Desc.Loop);
            }
            Request.Bus = t_Desc.Bus;
            Request.Gains = t_Desc.Gains;
            Request.Pitch = t_Desc.Pitch;
            Request.Loop = t_Desc.Loop;
            Request.Paused = t_Desc.Paused;
            Request.FadeInSeconds = t_Desc.FadeInSeconds;
            m_Shared->Requests.Push(std::move(Request));
            return Voice;
        }
        return {};
    }

    bool AudioEngine::IsActive(const VoiceHandle t_Voice) const
    {
        return t_Voice.Index < m_Slots.size() && m_Slots[t_Voice.Index].InUse &&
               m_Slots[t_Voice.Index].Generation == t_Voice.Generation;
    }

    void AudioEngine::StopVoice(const VoiceHandle t_Voice, const float t_FadeSeconds)
    {
        if (IsActive(t_Voice))
        {
            m_Shared->Requests.Push(StopVoiceRequest{t_Voice, t_FadeSeconds});
        }
    }

    void AudioEngine::SetVoicePaused(const VoiceHandle t_Voice, const bool t_Paused, const float t_FadeSeconds)
    {
        if (IsActive(t_Voice))
        {
            m_Shared->Requests.Push(SetVoicePausedRequest{t_Voice, t_Paused, t_FadeSeconds});
        }
    }

    void AudioEngine::SetVoiceGains(const VoiceHandle t_Voice, const StereoGains& t_Gains)
    {
        if (IsActive(t_Voice))
        {
            m_Shared->Requests.Push(SetVoiceGainsRequest{t_Voice, t_Gains});
        }
    }

    void AudioEngine::SetVoicePitch(const VoiceHandle t_Voice, const float t_Pitch)
    {
        if (IsActive(t_Voice))
        {
            m_Shared->Requests.Push(SetVoicePitchRequest{t_Voice, t_Pitch});
        }
    }

    void AudioEngine::SetBusVolume(const AudioBus t_Bus, const float t_Volume)
    {
        m_Shared->Requests.Push(SetBusVolumeRequest{t_Bus, t_Volume});
    }

    void AudioEngine::CollectEnded()
    {
        m_Shared->Released.Drain(
            [this](ReleasedVoice& t_Released)
            {
                if (IsActive(t_Released.Voice))
                {
                    Slot& Freed = m_Slots[t_Released.Voice.Index];
                    Freed.InUse = false;
                    ++Freed.Generation;
                }
                t_Released = {};
            });
    }

    uint32 AudioEngine::GetActiveVoiceCount() const
    {
        uint32 Count = 0;
        for (const Slot& Each : m_Slots)
        {
            Count += Each.InUse ? 1 : 0;
        }
        return Count;
    }

    void AudioEngine::RenderBlock(Shared& t_Shared, float* t_Out, const uint32 t_Frames)
    {
        FLING_PROFILE_SCOPE("Audio.Block");
        t_Shared.Requests.Drain([&t_Shared](AudioRequest& t_Request) { t_Shared.Mixer.Apply(t_Request); });
        t_Shared.Mixer.Render(t_Out, t_Frames);
        t_Shared.Mixer.TakeReleased([&t_Shared](ReleasedVoice&& t_Released)
                                    { t_Shared.Released.Push(std::move(t_Released)); });
    }

    void AudioEngine::RenderOffline(const std::span<float> t_Out)
    {
        assert(!IsThreaded() && "The mixer belongs to the audio thread");
        if (!IsThreaded())
        {
            RenderBlock(*m_Shared, t_Out.data(), static_cast<uint32>(t_Out.size() / AudioOutputChannels));
        }
    }

    const char* AudioBackendName(const AudioBackend t_Backend)
    {
        switch (t_Backend)
        {
        case AudioBackend::Auto:
            return "auto";
        case AudioBackend::Wasapi:
            return "wasapi";
        case AudioBackend::Pulse:
            return "pulse";
        case AudioBackend::Alsa:
            return "alsa";
        case AudioBackend::Null:
            return "null";
        }
        return "unknown";
    }

    bool ParseAudioBackend(const StringView t_Name, AudioBackend& t_Out)
    {
        for (const AudioBackend Backend :
             {AudioBackend::Auto, AudioBackend::Wasapi, AudioBackend::Pulse, AudioBackend::Alsa, AudioBackend::Null})
        {
            if (t_Name == AudioBackendName(Backend))
            {
                t_Out = Backend;
                return true;
            }
        }
        return false;
    }
} // namespace Fling
