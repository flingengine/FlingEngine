#pragma once

#include "FlingMath.h"
#include "FlingTypes.h"
#include "GraphicsAPI.h"
#include "Lighting/PointLight.hpp"

#include <array>
#include <span>
#include <vector>

/** Where the cameras of the shadow maps are. No GPU: the tests call these. */
namespace Fling::ShadowMath
{
    inline constexpr uint32 CascadeCount = 3;

    /** The depth where each cascade ends: near cascades are short, so near shadows are sharp */
    GRAPHICS_API std::array<float, CascadeCount> CascadeSplits(float t_Near, float t_Distance);

    struct Cascade
    {
        glm::mat4 ViewProjection{1.0f};
        /** The size of one texel of the map, in world units */
        float TexelSize = 0.0f;
    };

    /**
     * The sun camera of one part of the view, from t_Near to t_Far along the view axis. Its size depends only on the
     * shape of the part, and it moves in whole texels, so the edges of shadows do not crawl when the camera moves or
     * turns.
     *
     * @param t_View       The view matrix of the camera
     * @param t_FovY       The vertical field of view, in radians
     * @param t_Direction  Where the light goes
     */
    GRAPHICS_API Cascade MakeCascade(const glm::mat4& t_View,
                                     float t_FovY,
                                     float t_Aspect,
                                     float t_Near,
                                     float t_Far,
                                     const glm::vec3& t_Direction,
                                     uint32 t_Resolution);

    /** The six cameras of a point light: +x, -x, +y, -y, +z, -z */
    GRAPHICS_API std::array<glm::mat4, 6> PointViews(const glm::vec3& t_Position, float t_Range);

    /**
     * The lights that get a shadow this frame: of those that cast one, the t_Max that light the view the most (strong
     * and near the camera), with the order of the list for equal ones. The same input gives the same lights.
     *
     * @return Indices into t_Lights
     */
    GRAPHICS_API std::vector<uint32>
    ChoosePointShadows(std::span<const PointLight> t_Lights, const glm::vec3& t_Camera, uint32 t_Max);
} // namespace Fling::ShadowMath
