#pragma once

#include "FlingTypes.h"

namespace Fling
{
    /**
     * Caps for deferred directional and point lights.
     * Sandbox uses MaxPointLights when it spawns the light grid.
     */
    struct DeferredLightSettings
    {
        /** Dir Lights */
        static constexpr uint32 MaxDirectionalLights = 8;

        /** Point Lights */
        static constexpr uint32 MaxPointLights = 1024;
    };
} // namespace Fling
