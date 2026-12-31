#include "ShadowMath.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace Fling::ShadowMath
{
    namespace
    {
        /** How far toward the sun a mesh can be and still cast a shadow into a cascade */
        constexpr float CasterReach = 500.0f;
    } // namespace

    std::array<float, CascadeCount> CascadeSplits(const float t_Near, const float t_Distance)
    {
        std::array<float, CascadeCount> Out{};
        for (uint32 i = 0; i < CascadeCount; ++i)
        {
            const float Part = static_cast<float>(i + 1) / CascadeCount;
            const float Even = t_Near + (t_Distance - t_Near) * Part;
            const float Growing = t_Near * std::pow(t_Distance / t_Near, Part);
            Out[i] = glm::mix(Even, Growing, 0.7f);
        }
        Out[CascadeCount - 1] = t_Distance;
        return Out;
    }

    Cascade MakeCascade(const glm::mat4& t_View,
                        const float t_FovY,
                        const float t_Aspect,
                        const float t_Near,
                        const float t_Far,
                        const glm::vec3& t_Direction,
                        const uint32 t_Resolution)
    {
        // The smallest sphere around the part that has its centre on the view axis. It does not change when the
        // camera turns
        const float TanY = std::tan(t_FovY * 0.5f);
        const float Wide = TanY * TanY * (1.0f + t_Aspect * t_Aspect);
        const float Middle = std::min((t_Near + t_Far) * 0.5f * (1.0f + Wide), t_Far);
        const float FarCorner = std::sqrt((t_Far - Middle) * (t_Far - Middle) + t_Far * t_Far * Wide);
        const float NearCorner = std::sqrt((Middle - t_Near) * (Middle - t_Near) + t_Near * t_Near * Wide);
        // Rounded up, so that rounding errors do not change the size from frame to frame
        const float Radius = std::ceil(std::max(FarCorner, NearCorner) * 16.0f) / 16.0f;
        const glm::vec3 Centre = glm::vec3(glm::inverse(t_View) * glm::vec4(0.0f, 0.0f, -Middle, 1.0f));

        const float Length = glm::length(t_Direction);
        const glm::vec3 Forward = Length > 0.0f ? t_Direction / Length : glm::vec3(0.0f, -1.0f, 0.0f);
        const glm::vec3 Up = std::abs(Forward.y) > 0.99f ? glm::vec3(0.0f, 0.0f, 1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
        const glm::mat4 Light = glm::lookAt(glm::vec3(0.0f), Forward, Up);

        const float Texel = 2.0f * Radius / static_cast<float>(t_Resolution);
        glm::vec3 At = glm::vec3(Light * glm::vec4(Centre, 1.0f));
        At.x = std::floor(At.x / Texel) * Texel;
        At.y = std::floor(At.y / Texel) * Texel;

        // The light looks along -z of its view space
        const glm::mat4 Projection = glm::ortho(
            At.x - Radius, At.x + Radius, At.y - Radius, At.y + Radius, -At.z - Radius - CasterReach, -At.z + Radius);
        return {Projection * Light, Texel};
    }

    std::array<glm::mat4, 6> PointViews(const glm::vec3& t_Position, const float t_Range)
    {
        const std::array<glm::vec3, 6> Forward = {
            glm::vec3{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
        // A little over 90 degrees, so that the filter at the edge of a face has texels to read
        const glm::mat4 Projection = glm::perspective(glm::radians(92.0f), 1.0f, 0.05f, std::max(t_Range, 0.1f));
        std::array<glm::mat4, 6> Out{};
        for (size_t i = 0; i < Out.size(); ++i)
        {
            const glm::vec3 Up = i == 2 || i == 3 ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0);
            Out[i] = Projection * glm::lookAt(t_Position, t_Position + Forward[i], Up);
        }
        return Out;
    }

    std::vector<uint32>
    ChoosePointShadows(const std::span<const PointLight> t_Lights, const glm::vec3& t_Camera, const uint32 t_Max)
    {
        std::vector<std::pair<float, uint32>> Scored;
        for (uint32 i = 0; i < t_Lights.size(); ++i)
        {
            const PointLight& Light = t_Lights[i];
            if (!Light.CastShadows || Light.Intensity <= 0.0f || Light.Range <= 0.0f)
            {
                continue;
            }
            const glm::vec3 To = glm::vec3(Light.Pos) - t_Camera;
            const float Score = Light.Intensity * Light.Range * Light.Range / std::max(glm::dot(To, To), 1.0f);
            Scored.emplace_back(Score, i);
        }
        std::ranges::stable_sort(Scored, [](const auto& t_A, const auto& t_B) { return t_A.first > t_B.first; });
        std::vector<uint32> Out;
        for (size_t i = 0; i < Scored.size() && i < t_Max; ++i)
        {
            Out.push_back(Scored[i].second);
        }
        return Out;
    }
} // namespace Fling::ShadowMath
