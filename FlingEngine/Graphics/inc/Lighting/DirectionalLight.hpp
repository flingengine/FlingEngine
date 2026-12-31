#pragma once

#include "Ecs/Component.h"
#include "FlingMath.h"

namespace Fling
{
    /**
     * Simple representation of a directional light for Fling
     */
    struct alignas(16) DirectionalLight
    {
        static constexpr ComponentInfo Component{.Name = "DirectionalLight"};

        alignas(16) glm::vec4 DiffuseColor{1.0f};
        alignas(16) glm::vec4 Direction{1.0f, -1.0f, -0.5f, 1.0f};
        alignas(4) float Intensity = 1.0f;

        /** Meshes block this light. The first light that casts shadows has them */
        bool CastShadows = true;
    };
} // namespace Fling
