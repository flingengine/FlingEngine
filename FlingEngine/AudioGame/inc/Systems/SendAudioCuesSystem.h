#pragma once

#include "AudioComponents.h"
#include "AudioCueChannel.h"
#include "Ecs/EngineOrder.h"
#include "Ecs/SimTime.h"
#include "Ecs/SystemBase.h"

namespace Fling
{
    /**
     * Sends the one-shot sounds of the tick to the frame side, stamped with the tick. A resimulation runs it again, and
     * then it sends nothing.
     *
     * When play stops, it also takes back what gameplay set for the session: the pauses, the overlay and the volumes.
     * That is not in OnPlayBegin, because the OnPlayBegin of a game system can already set them.
     */
    class SendAudioCuesSystem final : public System<SendAudioCuesSystem,
                                                    Access<Read<SimTime>,
                                                           Consume<AudioCues>,
                                                           Write<AudioCueLink>,
                                                           Write<AudioPause>,
                                                           Write<AudioVolume>,
                                                           Write<MusicOverlay>>>
    {
    public:
        static constexpr SystemInfo Info{.Name = "Audio.SendCues", .In = Order::ResolveDeferred};

        void OnPlayBegin(Context& ctx) const;

        void FixedUpdate(Context& ctx) const;

        void OnPlayEnd(Context& ctx) const;
    };
} // namespace Fling
