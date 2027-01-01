#include "AudioClip.h"
#include "AudioScene.h"
#include "Logger.h"
#include "MathUtils.h"
#include "PlatformTime.h"
#include "Profiler.h"
#include "ResourceManager.h"
#include "SpatialMath.h"

#include <cmath>
#include <utility>

namespace Fling
{
    namespace
    {
        /** How often the log can say that sounds are lost. */
        constexpr int64 NoVoiceWarningNs = 1'000'000'000;

        SpatialMath::Settings SettingsOf(const AudioEmitter& t_Emitter)
        {
            return {.SpatialBlend = t_Emitter.SpatialBlend,
                    .MinDistance = t_Emitter.MinDistance,
                    .MaxDistance = t_Emitter.MaxDistance};
        }

        bool IsOutOfRange(const SpatialMath::Settings& t_Settings,
                          const ListenerPose& t_Listener,
                          const glm::vec3& t_Position)
        {
            const glm::vec3 Offset = t_Position - t_Listener.Position;
            return SpatialMath::IsOutOfRange(t_Settings, std::sqrt(glm::dot(Offset, Offset)));
        }

        /** The same volume in both channels. */
        StereoGains FlatGains(const float t_Volume)
        {
            return {.LeftToLeft = t_Volume, .LeftToRight = 0.0f, .RightToLeft = 0.0f, .RightToRight = t_Volume};
        }

        SpatialMath::Settings SettingsOf(const AudioCue& t_Cue)
        {
            return {.SpatialBlend = 1.0f, .MinDistance = t_Cue.MinDistance, .MaxDistance = t_Cue.MaxDistance};
        }

        bool IsOutOfRange(const AudioCue& t_Cue, const ListenerPose& t_Listener)
        {
            return t_Cue.Position && IsOutOfRange(SettingsOf(t_Cue), t_Listener, *t_Cue.Position);
        }

        StereoGains GainsOf(const AudioCue& t_Cue, const ListenerPose& t_Listener)
        {
            return t_Cue.Position ? SpatialMath::Gains(SettingsOf(t_Cue), t_Listener, *t_Cue.Position, t_Cue.Volume)
                                  : FlatGains(t_Cue.Volume);
        }
    } // namespace

    AudioScene::AudioScene(AudioEngine& t_Engine, std::shared_ptr<AudioCueChannel> t_Cues)
        : m_Engine(t_Engine), m_Channel(std::move(t_Cues))
    {
    }

    AudioScene::~AudioScene()
    {
        StopAll();
    }

    void AudioScene::SetVolume(const AudioBus t_Bus, const float t_Volume)
    {
        m_UserVolumes[static_cast<size_t>(t_Bus)] = std::isfinite(t_Volume) ? Math::Clamp(t_Volume, 0.0f, 1.0f) : 1.0f;
    }

    void AudioScene::Update(const AudioSnapshot& t_Snapshot, const ListenerPose& t_Camera)
    {
        ++m_Frame;
        m_Engine.CollectEnded();
        UpdateVolumes(t_Snapshot.Volume);

        const uint64 Session = m_Channel->Session;
        if (Session != m_Session)
        {
            // Play started or stopped. The entities and the ticks of the old session mean nothing now
            StopAll();
            m_Session = Session;
        }
        m_Channel->Cues.Drain(
            [this](StampedCue& t_Cue)
            {
                if (t_Cue.Session == m_Session)
                {
                    m_Waiting.push_back(std::move(t_Cue));
                }
            });
        if (!m_Channel->Playing)
        {
            return;
        }

        m_Listener = t_Snapshot.HasListener ? t_Snapshot.Listener : t_Camera;
        m_Pause = t_Snapshot.Pause;
        UpdateMusic(t_Snapshot);
        UpdateEmitters(t_Snapshot);
        UpdateCues(t_Snapshot.Tick);
    }

    void AudioScene::UpdateVolumes(const AudioVolume& t_Gameplay)
    {
        const std::array<float, AudioBusCount> Gameplay{
            t_Gameplay.Master, t_Gameplay.Music, t_Gameplay.Effects, t_Gameplay.Ui};
        for (size_t i = 0; i < Gameplay.size(); ++i)
        {
            const float Wanted = std::isfinite(Gameplay[i]) ? Math::Max(Gameplay[i], 0.0f) : 1.0f;
            const float Volume = m_UserVolumes[i] * Wanted;
            if (Volume != m_SentVolumes[i])
            {
                m_SentVolumes[i] = Volume;
                m_Engine.SetBusVolume(static_cast<AudioBus>(i), Volume);
            }
        }
    }

    void AudioScene::UpdateEmitters(const AudioSnapshot& t_Snapshot)
    {
        FLING_PROFILE_SCOPE("Audio.UpdateEmitters");
        for (const AudioSnapshot::Item& Item : t_Snapshot.Emitters)
        {
            EmitterVoice& Voice = m_Emitters[Item.Key];
            Voice.Frame = m_Frame;
            UpdateEmitter(Voice, Item.Emitter, Item.Position);
        }

        // An entity that is gone takes its sound with it
        for (auto It = m_Emitters.begin(); It != m_Emitters.end();)
        {
            if (It->second.Frame != m_Frame)
            {
                Stop(It->second.Playing, FadeSeconds);
                It = m_Emitters.erase(It);
            }
            else
            {
                ++It;
            }
        }
    }

    void AudioScene::UpdateEmitter(EmitterVoice& t_Voice, const AudioEmitter& t_Emitter, const glm::vec3& t_Position)
    {
        const bool bStopped = t_Emitter.State == AudioState::Stopped || t_Emitter.Clip.empty();
        if (t_Voice.Clip != t_Emitter.Clip)
        {
            t_Voice.Loaded = t_Emitter.Clip.empty() ? nullptr : AudioClip::Load(AssetPath(t_Emitter.Clip));
        }
        if (bStopped || t_Voice.Clip != t_Emitter.Clip || t_Voice.Bus != t_Emitter.Bus ||
            t_Voice.Loop != t_Emitter.Loop || t_Voice.RestartCount != t_Emitter.RestartCount)
        {
            Stop(t_Voice.Playing, FadeSeconds);
            t_Voice.Started = false;
            t_Voice.Clip = t_Emitter.Clip;
            t_Voice.Bus = t_Emitter.Bus;
            t_Voice.Loop = t_Emitter.Loop;
            t_Voice.RestartCount = t_Emitter.RestartCount;
        }
        if (bStopped || !t_Voice.Loaded || !t_Voice.Loaded->IsLoaded())
        {
            return;
        }

        const SpatialMath::Settings Settings = SettingsOf(t_Emitter);
        const bool bPaused = t_Emitter.State == AudioState::Paused || IsHeld(t_Emitter.Bus);
        const bool bOutOfRange = IsOutOfRange(Settings, m_Listener, t_Position);
        const StereoGains Gains = SpatialMath::Gains(Settings, m_Listener, t_Position, t_Emitter.Volume);
        if (t_Voice.Started)
        {
            if (bOutOfRange && t_Emitter.Loop && !bPaused)
            {
                // Give the voice to a sound that can be heard. The loop starts again when it is near
                Stop(t_Voice.Playing, FadeSeconds);
                t_Voice.Started = false;
                return;
            }
            Follow(t_Voice.Playing, Gains, t_Emitter.Pitch);
            Hold(t_Voice.Playing, bPaused, FadeSeconds);
            return;
        }

        if (bPaused || (bOutOfRange && t_Emitter.Loop))
        {
            return;
        }
        t_Voice.Started = true;
        if (bOutOfRange)
        {
            // Too far away to hear it start. It does not start later, in the middle of something else
            return;
        }
        const bool bStarted = Start(t_Voice.Playing,
                                    VoiceDesc{.Clip = t_Voice.Loaded,
                                              .Bus = t_Emitter.Bus,
                                              .Gains = Gains,
                                              .Pitch = t_Emitter.Pitch,
                                              .Loop = t_Emitter.Loop});
        // A loop tries again until a voice is free. A sound that plays one time is lost
        t_Voice.Started = bStarted || !t_Emitter.Loop;
    }

    void AudioScene::UpdateCues(const uint64 t_ShownTick)
    {
        FLING_PROFILE_SCOPE("Audio.UpdateCues");
        std::erase_if(m_Cues, [this](const CueVoice& t_Cue) { return !m_Engine.IsActive(t_Cue.Playing.Handle); });
        for (CueVoice& Each : m_Cues)
        {
            Follow(Each.Playing, GainsOf(Each.Cue, m_Listener), Each.Cue.Pitch);
            Hold(Each.Playing, IsHeld(Each.Cue.Bus), FadeSeconds);
        }

        uint32 Held = 0;
        std::erase_if(
            m_Waiting,
            [&](StampedCue& t_Waiting)
            {
                if (t_Waiting.Tick > t_ShownTick)
                {
                    return false;
                }
                AudioCue& Cue = t_Waiting.Cue;
                if (IsHeld(Cue.Bus))
                {
                    return ++Held > MaxHeldCues;
                }
                if (Cue.Clip.empty() || IsOutOfRange(Cue, m_Listener))
                {
                    return true;
                }

                const AssetPath Path(Cue.Clip);
                if (!ResourceManager::Get().IsLoaded(Path.GetId()))
                {
                    F_LOG_WARN("Audio: {} loads when its first cue plays. Load it in Game::Init with AudioClip::Load",
                               Cue.Clip);
                }
                const std::shared_ptr<AudioClip> Clip = AudioClip::Load(Path);
                if (!Clip || !Clip->IsLoaded())
                {
                    return true;
                }
                CueVoice Started;
                if (Start(
                        Started.Playing,
                        VoiceDesc{.Clip = Clip, .Bus = Cue.Bus, .Gains = GainsOf(Cue, m_Listener), .Pitch = Cue.Pitch}))
                {
                    Started.Cue = std::move(Cue);
                    m_Cues.push_back(std::move(Started));
                }
                return true;
            });
    }

    void AudioScene::UpdateMusic(const AudioSnapshot& t_Snapshot)
    {
        FLING_PROFILE_SCOPE("Audio.UpdateMusic");
        const MusicOverlay& Overlay = t_Snapshot.Overlay;
        const bool bOverlay = !Overlay.Clip.empty();
        const bool bHeld = IsHeld(AudioBus::Music);
        const bool bOverlayChanged = std::exchange(m_HadOverlay, bOverlay) != bOverlay;

        UpdateTrack(m_Overlay, Overlay.Clip, Overlay.Volume, Overlay.FadeSeconds, bHeld, FadeSeconds);
        UpdateTrack(m_Music,
                    t_Snapshot.Music.Clip,
                    t_Snapshot.Music.Volume,
                    t_Snapshot.Music.FadeSeconds,
                    bHeld || bOverlay,
                    bOverlayChanged ? Overlay.FadeSeconds : FadeSeconds);

        // A clip on its way out does not come back, so it does not hold its place. It ends, as fast as the rest goes
        if (bHeld)
        {
            EndLeaving(m_Overlay, FadeSeconds);
            EndLeaving(m_Music, FadeSeconds);
        }
        else if (bOverlay)
        {
            EndLeaving(m_Music, Overlay.FadeSeconds);
        }
    }

    void AudioScene::UpdateTrack(MusicTrack& t_Track,
                                 const StringView t_Clip,
                                 const float t_Volume,
                                 const float t_Fade,
                                 const bool t_Paused,
                                 const float t_PauseFade)
    {
        std::erase_if(t_Track.Leaving,
                      [this](const LeavingVoice& t_Voice) { return !m_Engine.IsActive(t_Voice.Handle); });
        if (t_Track.Clip != t_Clip)
        {
            t_Track.Leaving.push_back({t_Track.Playing.Handle, t_Fade});
            Stop(t_Track.Playing, t_Fade);
            t_Track.Clip = t_Clip;
            t_Track.Started = false;
        }
        if (t_Clip.empty())
        {
            return;
        }
        if (t_Track.Started)
        {
            Follow(t_Track.Playing, FlatGains(t_Volume), 1.0f);
            Hold(t_Track.Playing, t_Paused, t_PauseFade);
            return;
        }
        if (t_Paused)
        {
            return;
        }
        const std::shared_ptr<AudioClip> Clip = AudioClip::Load(AssetPath(t_Clip), AudioLoadMode::Stream);
        // A clip that is not loaded does not load later. With no free voice, the next frame tries again
        t_Track.Started = !Clip || !Clip->IsLoaded() ||
                          Start(t_Track.Playing,
                                VoiceDesc{.Clip = Clip,
                                          .Bus = AudioBus::Music,
                                          .Gains = FlatGains(t_Volume),
                                          .Loop = true,
                                          .FadeInSeconds = t_Fade,
                                          .UseMusicVoices = true});
    }

    void AudioScene::EndLeaving(MusicTrack& t_Track, const float t_Fade)
    {
        for (LeavingVoice& Each : t_Track.Leaving)
        {
            // Not longer than before. The voice also hears it only one time
            if (t_Fade < Each.Fade)
            {
                Each.Fade = t_Fade;
                m_Engine.StopVoice(Each.Handle, t_Fade);
            }
        }
    }

    void AudioScene::StopAll()
    {
        for (auto& [Key, Each] : m_Emitters)
        {
            Stop(Each.Playing, FadeSeconds);
        }
        for (CueVoice& Each : m_Cues)
        {
            Stop(Each.Playing, FadeSeconds);
        }
        for (MusicTrack* const Track : {&m_Music, &m_Overlay})
        {
            Stop(Track->Playing, FadeSeconds);
            EndLeaving(*Track, FadeSeconds);
        }
        m_Emitters.clear();
        m_Cues.clear();
        m_Waiting.clear();
        m_Music = {};
        m_Overlay = {};
        m_HadOverlay = false;
    }

    bool AudioScene::Start(Voice& t_Voice, const VoiceDesc& t_Desc)
    {
        t_Voice = Voice{.Handle = m_Engine.PlayVoice(t_Desc), .Gains = t_Desc.Gains, .Pitch = t_Desc.Pitch};
        if (t_Voice.Handle.IsValid())
        {
            return true;
        }
        if (const int64 NowNs = PlatformTime::NowNanoseconds(); NowNs >= m_NextNoVoiceWarningNs)
        {
            m_NextNoVoiceWarningNs = NowNs + NoVoiceWarningNs;
            F_LOG_WARN("Audio: too many sounds play at the same time. Some are not heard");
        }
        return false;
    }

    void AudioScene::Stop(Voice& t_Voice, const float t_Fade)
    {
        m_Engine.StopVoice(t_Voice.Handle, t_Fade);
        t_Voice = {};
    }

    void AudioScene::Follow(Voice& t_Voice, const StereoGains& t_Gains, const float t_Pitch)
    {
        if (t_Voice.Gains != t_Gains)
        {
            t_Voice.Gains = t_Gains;
            m_Engine.SetVoiceGains(t_Voice.Handle, t_Gains);
        }
        if (t_Voice.Pitch != t_Pitch)
        {
            t_Voice.Pitch = t_Pitch;
            m_Engine.SetVoicePitch(t_Voice.Handle, t_Pitch);
        }
    }

    void AudioScene::Hold(Voice& t_Voice, const bool t_Paused, const float t_Fade)
    {
        if (t_Voice.Paused != t_Paused)
        {
            t_Voice.Paused = t_Paused;
            m_Engine.SetVoicePaused(t_Voice.Handle, t_Paused, t_Fade);
        }
    }

    bool AudioScene::IsHeld(const AudioBus t_Bus) const
    {
        switch (t_Bus)
        {
        case AudioBus::Music:
            return m_Held || m_Pause.Music;
        case AudioBus::Effects:
            return m_Held || m_Pause.Effects;
        case AudioBus::Ui:
            return m_Held || m_Pause.Ui;
        case AudioBus::Master:
            break;
        }
        return m_Held;
    }
} // namespace Fling
