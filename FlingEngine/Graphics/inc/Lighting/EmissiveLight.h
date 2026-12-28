#pragma once

#include "FlingMath.h"
#include "FlingTypes.h"
#include "Frustum.h"
#include "GraphicsAPI.h"
#include "Lighting/PointLight.hpp"

#include <vector>

namespace Fling
{
    class Json;

    /**
     * The light that each mesh with a material throws on what is around it: the "light" of a .mat file. The renderer
     * makes point lights from it, so nobody has to place them. See Skills/shaders.md.
     *
     * TODO: replace this with global illumination, which finds the light from SurfaceOutput.Emissive itself. These
     * lights are an estimate: the author gives the color, they have no shadows, and they do not change with the
     * pattern of the surface. The "light" key can then go. See Plans/live-iteration.md, step 10.
     */
    struct EmissiveLight
    {
        /** A longer mesh gets more than one light, in a row along its longest side, but not more than this */
        static constexpr uint32 MaxLightsPerMesh = 4;

        glm::vec3 Color{1.0f};
        /** All the lights of one mesh together */
        float Intensity = 0.0f;
        /** How far the light goes from the surface of the mesh, in world units */
        float Range = 5.0f;
        /** Moves the lights away from the center of the mesh, in world units. A flat mesh on a floor needs it. */
        glm::vec3 Offset{0.0f};

        bool IsOn() const { return Intensity > 0.0f && Range > 0.0f; }

        /**
         * Read the "light" of a .mat file. Every key can be left out: the intensity is then 1.
         *
         * @return False when a key is not known or has a wrong value. t_Out is then not changed.
         */
        GRAPHICS_API static bool FromJson(const Json& t_In, EmissiveLight& t_Out);

        /** Add the lights of one mesh. Nothing when it is off. */
        GRAPHICS_API void
        AddLights(const Aabb& t_LocalBounds, const glm::mat4& t_World, std::vector<PointLight>& t_Out) const;
    };
} // namespace Fling
