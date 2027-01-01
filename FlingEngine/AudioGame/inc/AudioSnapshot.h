#pragma once

#include "AudioComponents.h"
#include "AudioTypes.h"
#include "Ecs/Component.h"
#include "Ecs/Entity.h"
#include "FlingMath.h"
#include "FlingTypes.h"

#include <vector>

namespace Fling
{
    /**
     * Singleton of the frame side: what AudioScene needs from the world this frame. It is to AudioScene what
     * RenderSnapshot is to the renderer.
     */
    struct AudioSnapshot
    {
        static constexpr ComponentInfo Component{.Name = "AudioSnapshot",
                                                 .Kind = ComponentKind::Singleton,
                                                 .Domain = ComponentDomain::Presentation,
                                                 .Transient = true};

        struct Item
        {
            Entity Key = Entity::Null;
            AudioEmitter Emitter;

            /** World space, between the two ticks of the frame, as the picture is. */
            glm::vec3 Position{0.0f};
        };

        std::vector<Item> Emitters;

        /** False: the ears are at the camera. */
        bool HasListener = false;
        ListenerPose Listener;
        MusicState Music;
        MusicOverlay Overlay;
        AudioPause Pause;
        AudioVolume Volume;

        /** The latest tick that the frame shows. */
        uint64 Tick = 0;
    };
} // namespace Fling
