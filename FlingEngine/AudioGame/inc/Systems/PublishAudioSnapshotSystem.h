#pragma once

#include "AudioComponents.h"
#include "AudioSnapshot.h"
#include "Components/CameraView.h"
#include "Components/Transform.h"
#include "Ecs/EngineOrder.h"
#include "Ecs/SimTime.h"
#include "Ecs/SystemBase.h"

namespace Fling
{
    /**
     * Copies what AudioScene needs out of the world into the AudioSnapshot singleton, one time each frame. The
     * positions are between the two ticks of the frame, as the ones of the renderer are, so a sound moves with its
     * picture.
     */
    class PublishAudioSnapshotSystem final : public System<PublishAudioSnapshotSystem,
                                                           Access<Read<RealFrameTime>,
                                                                  Read<Transform>,
                                                                  ReadBlend<Transform>,
                                                                  Read<Parent>,
                                                                  Read<LocalToWorld>,
                                                                  Read<CameraView>,
                                                                  Read<AudioEmitter>,
                                                                  Read<AudioListener>,
                                                                  Read<BackgroundMusic>,
                                                                  Read<MusicOverlay>,
                                                                  Read<AudioPause>,
                                                                  Read<AudioVolume>,
                                                                  Write<AudioSnapshot>>>
    {
    public:
        static constexpr SystemInfo Info{.Name = "Audio.PublishSnapshot", .In = Order::Render, .RunIn = WorldRole::All};

        void Update(Context& ctx) const;
    };
} // namespace Fling
