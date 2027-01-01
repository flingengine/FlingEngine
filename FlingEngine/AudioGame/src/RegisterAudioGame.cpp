#include "AudioComponents.h"
#include "AudioCueChannel.h"
#include "AudioSnapshot.h"
#include "Ecs/ModuleRegistration.h"
#include "RegisterAudioGame.h"
#include "Systems/PublishAudioSnapshotSystem.h"
#include "Systems/SendAudioCuesSystem.h"

// The AudioGame module's register file: every component type and system is listed here, and only this file includes
// the system headers.

namespace Fling
{
    void RegisterAudioGame(ModuleRegistration& t_Modules)
    {
        t_Modules.Component<AudioEmitter>(
            [](TypeBuilder<AudioEmitter>& t_Type)
            {
                t_Type.Category("Audio");
                t_Type.Field("clip", &AudioEmitter::Clip).Tooltip("A WAV, MP3 or Ogg file in the assets folder");
                t_Type.Field("bus", &AudioEmitter::Bus)
                    .Enum<AudioBus>({{"music", AudioBus::Music}, {"effects", AudioBus::Effects}, {"ui", AudioBus::Ui}});
                t_Type.Field("volume", &AudioEmitter::Volume).Range(0.0f, 1.0f);
                t_Type.Field("pitch", &AudioEmitter::Pitch).Range(0.01f, 8.0f);
                t_Type.Field("spatialBlend", &AudioEmitter::SpatialBlend)
                    .Range(0.0f, 1.0f)
                    .Tooltip("0 is a plain 2D sound, 1 is a sound in the world");
                t_Type.Field("minDistance", &AudioEmitter::MinDistance)
                    .Range(0.0f, 10000.0f)
                    .Tooltip("Full volume inside this distance");
                t_Type.Field("maxDistance", &AudioEmitter::MaxDistance)
                    .Range(0.0f, 10000.0f)
                    .Tooltip("Silent past this distance");
                t_Type.Field("loop", &AudioEmitter::Loop);
                t_Type.Field("state", &AudioEmitter::State)
                    .Enum<AudioState>({{"playing", AudioState::Playing},
                                       {"paused", AudioState::Paused},
                                       {"stopped", AudioState::Stopped}});
                t_Type.Field("restartCount", &AudioEmitter::RestartCount).Tooltip("Add 1 to play again from the start");
            });
        t_Modules.Component<AudioListener>();
        t_Modules.Component<BackgroundMusic>(
            [](TypeBuilder<BackgroundMusic>& t_Type)
            {
                t_Type.Category("Audio");
                t_Type.Field("clip", &BackgroundMusic::Clip);
                t_Type.Field("volume", &BackgroundMusic::Volume).Range(0.0f, 1.0f);
                t_Type.Field("fadeSeconds", &BackgroundMusic::FadeSeconds).Range(0.0f, 60.0f);
            });
        t_Modules.Component<MusicOverlay>(
            [](TypeBuilder<MusicOverlay>& t_Type)
            {
                t_Type.Field("clip", &MusicOverlay::Clip);
                t_Type.Field("volume", &MusicOverlay::Volume);
                t_Type.Field("fadeSeconds", &MusicOverlay::FadeSeconds);
            });
        t_Modules.Component<AudioPause>(
            [](TypeBuilder<AudioPause>& t_Type)
            {
                t_Type.Field("effects", &AudioPause::Effects);
                t_Type.Field("ui", &AudioPause::Ui);
                t_Type.Field("music", &AudioPause::Music);
            });
        t_Modules.Component<AudioVolume>();
        t_Modules.Component<AudioCues>();
        t_Modules.Component<AudioCueLink>();
        t_Modules.Component<AudioSnapshot>();

        t_Modules.System<SendAudioCuesSystem>();
        t_Modules.System<PublishAudioSnapshotSystem>();
    }
} // namespace Fling
