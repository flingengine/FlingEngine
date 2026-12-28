#include "Json.h"
#include "Lighting/EmissiveLight.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <utility>

namespace Fling
{
    bool EmissiveLight::FromJson(const Json& t_In, EmissiveLight& t_Out)
    {
        if (!t_In.IsObject())
        {
            return false;
        }
        // Not a search in a local constexpr array from a lambda: with MSVC 19.52 that finds every name, as if the
        // lambda has two copies of the array and compares the iterators of one with the end of the other
        for (const String& Key : t_In.Keys())
        {
            if (Key != "color" && Key != "intensity" && Key != "range" && Key != "offset")
            {
                return false;
            }
        }
        const auto Read = [&t_In](const StringView t_Key, const std::span<float> t_Values)
        {
            if (!t_In.Contains(t_Key))
            {
                return true;
            }
            std::vector<double> Numbers;
            if (!t_In.GetNumbers(t_Key, Numbers) || Numbers.size() != t_Values.size())
            {
                return false;
            }
            std::ranges::transform(
                Numbers, t_Values.begin(), [](const double t_Value) { return static_cast<float>(t_Value); });
            return true;
        };
        EmissiveLight Out;
        Out.Intensity = 1.0f;
        if (!Read("color", {&Out.Color.x, 3}) || !Read("intensity", {&Out.Intensity, 1}) ||
            !Read("range", {&Out.Range, 1}) || !Read("offset", {&Out.Offset.x, 3}) || Out.Intensity < 0.0f ||
            Out.Range <= 0.0f)
        {
            return false;
        }
        t_Out = Out;
        return true;
    }

    void
    EmissiveLight::AddLights(const Aabb& t_LocalBounds, const glm::mat4& t_World, std::vector<PointLight>& t_Out) const
    {
        if (!IsOn())
        {
            return;
        }
        // The box of the mesh in the world: its center, and the half of each of its sides
        glm::vec3 Center(t_World[3]);
        std::array<glm::vec3, 3> Sides = {};
        if (t_LocalBounds.IsValid())
        {
            Center = glm::vec3(t_World * glm::vec4((t_LocalBounds.Min + t_LocalBounds.Max) * 0.5f, 1.0f));
            const glm::vec3 Half = (t_LocalBounds.Max - t_LocalBounds.Min) * 0.5f;
            for (int32 i = 0; i < 3; ++i)
            {
                Sides[i] = glm::vec3(t_World[i]) * Half[i];
            }
        }
        // The longest first. Not std::stable_sort, which allocates, and this runs for each mesh in each frame
        const auto Order = [&Sides](const size_t t_First, const size_t t_Second)
        {
            if (glm::length(Sides[t_First]) < glm::length(Sides[t_Second]))
            {
                std::swap(Sides[t_First], Sides[t_Second]);
            }
        };
        Order(0, 1);
        Order(1, 2);
        Order(0, 1);
        const float Longest = glm::length(Sides[0]);
        const float Middle = glm::length(Sides[1]);

        // One light for each part that is about as long as it is wide
        const float Parts = std::round(Longest / std::max(Middle, 0.0001f));
        const float Count = std::clamp(Parts, 1.0f, static_cast<float>(MaxLightsPerMesh));
        for (float i = 0.0f; i < Count; ++i)
        {
            PointLight& Light = t_Out.emplace_back();
            Light.DiffuseColor = glm::vec4(Color, 1.0f);
            Light.Pos = glm::vec4(Center + Offset + Sides[0] * ((2.0f * i + 1.0f) / Count - 1.0f), 1.0f);
            Light.Intensity = Intensity / Count;
            Light.Range = Range + Middle;
        }
    }
} // namespace Fling
