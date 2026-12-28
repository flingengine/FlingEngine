#pragma once

#include "FlingMath.h"
#include "FlingVulkan.h"
#include "GraphicsPipeline.h"

#include <cstddef>

namespace Fling
{
    /**
     * Basic Vertex outline for use with our vertex buffers
     */
    struct Vertex
    {
        glm::vec3 Pos{};
        glm::vec3 Color{};
        glm::vec3 Tangent{};
        glm::vec3 Normal{};
        glm::vec2 TexCoord{};

        bool operator==(const Vertex& other) const
        {
            return Pos == other.Pos && Color == other.Color && TexCoord == other.TexCoord && Tangent == other.Tangent;
        }

        /** Every field of a vertex, by the location that the shaders read it at. A program takes the ones it reads. */
        static const VertexLayout& Layout()
        {
            static constexpr VertexField Fields[] = {
                {0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, Pos)},
                {1, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, Color)},
                {2, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, Tangent)},
                {3, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, Normal)},
                {4, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, TexCoord)},
            };
            static constexpr VertexLayout Value = {sizeof(Vertex), Fields};
            return Value;
        }
    };
} // namespace Fling

// Hash function for a vertex so that we can put thing std::maps and what not
// @see https://vulkan-tutorial.com/Loading_models
namespace std
{
    template <>
    struct hash<Fling::Vertex>
    {
        size_t operator()(Fling::Vertex const& vertex) const
        {
            return ((hash<glm::vec3>()(vertex.Pos) ^ (hash<glm::vec3>()(vertex.Color) << 1)) >> 1) ^
                   (hash<glm::vec2>()(vertex.TexCoord) << 1);
        }
    };
} // namespace std