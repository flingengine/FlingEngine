#pragma once

#include "FlingMath.h"
#include "FlingTypes.h"
#include "GraphicsAPI.h"

#include <array>

namespace Fling
{
    /**
     * The diffuse light that a sky gives, as nine numbers of spherical harmonics for each color (Ramamoorthi and
     * Hanrahan, 2001). The cosine lobe and the basis constants are already in them: the light on a surface with the
     * normal n is the sum in Irradiance, which Lighting/Scene.h does the same way.
     */
    struct SphericalHarmonics
    {
        std::array<glm::vec3, 9> Coefficients{};

        /** What a white matte surface with the normal t_Normal shows, in linear color */
        GRAPHICS_API glm::vec3 Irradiance(const glm::vec3& t_Normal) const;

        /** A sky with one color everywhere */
        GRAPHICS_API static SphericalHarmonics FromColor(const glm::vec3& t_Color);

        /**
         * @param t_Faces  The six faces in Vulkan cube layer order (+x, -x, +y, -y, +z, -z): RGBA bytes in sRGB, each
         *                 t_Size by t_Size
         */
        GRAPHICS_API static SphericalHarmonics FromCubemap(const std::array<const uint8*, 6>& t_Faces, uint32 t_Size);
    };
} // namespace Fling
