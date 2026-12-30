#include "DebugDraw.h"

#if WITH_DEBUG_DRAW

#include <catch2/catch_all.hpp>
#include <cmath>

using namespace Fling;

namespace
{
    constexpr DebugDraw::Style Red{.Color = glm::vec4(1.0f, 0.0f, 0.0f, 0.5f), .Width = 3.0f, .HiddenOpacity = 0.1f};

    glm::mat4 PlacedAndScaled(const glm::vec3& t_Position, const glm::vec3& t_Scale)
    {
        glm::mat4 World{1.0f};
        World[0][0] = t_Scale.x;
        World[1][1] = t_Scale.y;
        World[2][2] = t_Scale.z;
        World[3] = glm::vec4(t_Position, 1.0f);
        return World;
    }
} // namespace

TEST_CASE("DebugDraw::Line adds one line with its style", "[debugdraw]")
{
    DebugLines Out;
    DebugDraw::Line(Out, glm::vec3(1.0f, 2.0f, 3.0f), glm::vec3(4.0f, 5.0f, 6.0f), Red);
    REQUIRE(Out.Lines.size() == 1);
    REQUIRE(Out.Lines[0].From == glm::vec3(1.0f, 2.0f, 3.0f));
    REQUIRE(Out.Lines[0].To == glm::vec3(4.0f, 5.0f, 6.0f));
    REQUIRE(Out.Lines[0].Color == Red.Color);
    REQUIRE(Out.Lines[0].Width == 3.0f);
    REQUIRE(Out.Lines[0].HiddenOpacity == 0.1f);
}

TEST_CASE("DebugDraw::Box draws the 12 edges of the placed and scaled box", "[debugdraw]")
{
    DebugLines Out;
    const glm::vec3 Center{10.0f, 0.0f, -5.0f};
    DebugDraw::Box(Out, PlacedAndScaled(Center, glm::vec3(2.0f, 4.0f, 6.0f)), glm::vec3(0.5f), Red);
    REQUIRE(Out.Lines.size() == 12);

    // Every end is a corner, and each edge goes along one axis: 4 edges for each
    glm::ivec3 EdgesAlong{0};
    for (const DebugLine& Edge : Out.Lines)
    {
        REQUIRE(glm::abs(Edge.From - Center) == glm::vec3(1.0f, 2.0f, 3.0f));
        REQUIRE(glm::abs(Edge.To - Center) == glm::vec3(1.0f, 2.0f, 3.0f));
        const glm::vec3 Along = Edge.To - Edge.From;
        REQUIRE((Along.x != 0.0f) + (Along.y != 0.0f) + (Along.z != 0.0f) == 1);
        EdgesAlong += glm::ivec3(Along.x == 2.0f, Along.y == 4.0f, Along.z == 6.0f);
    }
    REQUIRE(EdgesAlong == glm::ivec3(4));
}

TEST_CASE("DebugDraw::Sphere stays round, with the longest axis as its scale", "[debugdraw]")
{
    DebugLines Out;
    const glm::vec3 Center{0.0f, 3.0f, 0.0f};
    DebugDraw::Sphere(Out, PlacedAndScaled(Center, glm::vec3(1.0f, 3.0f, -2.0f)), 0.5f, Red);
    REQUIRE(Out.Lines.size() == 3 * DebugDraw::CircleSegments);
    for (uint32 i = 0; i < Out.Lines.size(); ++i)
    {
        REQUIRE(glm::length(Out.Lines[i].From - Center) == Catch::Approx(1.5f));
        // Each circle is closed
        const bool Last = (i + 1) % DebugDraw::CircleSegments == 0;
        REQUIRE(Out.Lines[i].To == Out.Lines[Last ? i + 1 - DebugDraw::CircleSegments : i + 1].From);
    }
}

TEST_CASE("DebugDraw::Sphere with a zero scale has no NaN", "[debugdraw]")
{
    DebugLines Out;
    DebugDraw::Sphere(Out, PlacedAndScaled(glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)), 0.5f, Red);
    for (const DebugLine& Part : Out.Lines)
    {
        REQUIRE(std::isfinite(glm::length(Part.To - Part.From)));
    }
}

TEST_CASE("DebugDraw shapes give their color and thickness to every line", "[debugdraw]")
{
    DebugLines Out;
    DebugDraw::Box(Out, glm::mat4(1.0f), glm::vec3(0.5f), Red);
    DebugDraw::Sphere(Out, glm::mat4(1.0f), 0.5f, Red);
    REQUIRE(Out.Lines.size() == 12 + 3 * DebugDraw::CircleSegments);
    for (const DebugLine& Part : Out.Lines)
    {
        REQUIRE(Part.Color == Red.Color);
        REQUIRE(Part.Width == Red.Width);
        REQUIRE(Part.HiddenOpacity == Red.HiddenOpacity);
    }
}

#endif // WITH_DEBUG_DRAW
