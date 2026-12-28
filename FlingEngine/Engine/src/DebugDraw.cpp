#include "DebugDraw.h"
#if WITH_DEBUG_DRAW

#include "SimMath.h"

#include <array>

namespace Fling::DebugDraw
{
    namespace
    {
        using Circle = std::array<glm::vec2, CircleSegments>;

        Circle MakeUnitCircle()
        {
            Circle Points;
            for (uint32 i = 0; i < CircleSegments; ++i)
            {
                const float Angle = glm::two_pi<float>() * static_cast<float>(i) / static_cast<float>(CircleSegments);
                // SimMath: the same lines, and so the same pixels, on every platform
                SimMath::SinCos(Angle, Points[i].y, Points[i].x);
            }
            return Points;
        }
    } // namespace

    void Line(DebugLines& t_Out, const glm::vec3& t_From, const glm::vec3& t_To, const Style& t_Style)
    {
        t_Out.Lines.push_back(DebugLine{.From = t_From,
                                        .Width = t_Style.Width,
                                        .To = t_To,
                                        .HiddenOpacity = t_Style.HiddenOpacity,
                                        .Color = t_Style.Color});
    }

    void Box(DebugLines& t_Out, const glm::mat4& t_World, const glm::vec3& t_HalfExtents, const Style& t_Style)
    {
        // Bit 0, 1 and 2 of a corner's index: the positive side of x, y and z
        std::array<glm::vec3, 8> Corners;
        for (uint32 i = 0; i < Corners.size(); ++i)
        {
            const glm::vec3 Side{(i & 1u) ? 1.0f : -1.0f, (i & 2u) ? 1.0f : -1.0f, (i & 4u) ? 1.0f : -1.0f};
            Corners[i] = glm::vec3(t_World * glm::vec4(Side * t_HalfExtents, 1.0f));
        }
        for (uint32 i = 0; i < Corners.size(); ++i)
        {
            for (const uint32 Axis : {1u, 2u, 4u})
            {
                // Each edge once, from its corner on the negative side
                if ((i & Axis) == 0)
                {
                    Line(t_Out, Corners[i], Corners[i | Axis], t_Style);
                }
            }
        }
    }

    void Sphere(DebugLines& t_Out, const glm::mat4& t_World, const float t_Radius, const Style& t_Style)
    {
        static const Circle Unit = MakeUnitCircle();

        const glm::vec3 Center{t_World[3]};
        std::array<glm::vec3, 3> Axes{glm::vec3(t_World[0]), glm::vec3(t_World[1]), glm::vec3(t_World[2])};
        float Scale = 0.0f;
        for (glm::vec3& Axis : Axes)
        {
            const float Length = glm::length(Axis);
            Scale = glm::max(Scale, Length);
            // An axis with scale 0 has no direction: its circles become lines, not NaN
            Axis = Length > 0.0f ? Axis / Length : glm::vec3(0.0f);
        }

        const float Radius = t_Radius * Scale;
        for (uint32 Around = 0; Around < 3; ++Around)
        {
            const glm::vec3 U = Axes[(Around + 1) % 3] * Radius;
            const glm::vec3 V = Axes[(Around + 2) % 3] * Radius;
            for (uint32 i = 0; i < CircleSegments; ++i)
            {
                const glm::vec2& A = Unit[i];
                const glm::vec2& B = Unit[(i + 1) % CircleSegments];
                Line(t_Out, Center + U * A.x + V * A.y, Center + U * B.x + V * B.y, t_Style);
            }
        }
    }
} // namespace Fling::DebugDraw

#endif // WITH_DEBUG_DRAW
