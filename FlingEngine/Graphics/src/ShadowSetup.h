#pragma once

#include "FlingMath.h"
#include "FlingTypes.h"
#include "ShadowMath.h"

#include <array>
#include <vector>

namespace Fling
{
    /**
     * The shadows of one frame: which lights cast them, and the camera of each layer of the maps. OffscreenSubpass
     * makes it and draws the maps, and GeometrySubpass reads it.
     */
    struct ShadowSetup
    {
        /** The most point lights with a shadow in one frame */
        static constexpr uint32 MaxPointShadows = 4;

        static constexpr uint32 MaxViews = ShadowMath::CascadeCount + MaxPointShadows * 6;

        /** The index of the directional light with cascades, or -1 */
        int32 Sun = -1;
        std::array<float, ShadowMath::CascadeCount> Splits{};
        std::array<float, ShadowMath::CascadeCount> TexelSizes{};
        /** The cascades first, then six for each point light with a shadow */
        std::array<glm::mat4, MaxViews> Views{};
        /** The point lights with a shadow (indices into RenderSnapshot::PointLights), in the order of the layers */
        std::vector<uint32> PointLights;

        /** True when a light casts a shadow this frame */
        bool Any() const { return Sun >= 0 || !PointLights.empty(); }
    };
} // namespace Fling
