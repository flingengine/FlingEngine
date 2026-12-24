#include "FirstPersonCamera.h"

#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstring>
#include <memory>
#include <new>

using namespace Fling;

TEST_CASE("FirstPersonCamera does not read old memory", "[Camera]")
{
    // Old memory whose floats are all NaN: a member that nothing sets keeps it
    alignas(FirstPersonCamera) unsigned char Memory[sizeof(FirstPersonCamera)];
    std::memset(Memory, 0xFF, sizeof(Memory));
    FirstPersonCamera* const Camera = new (Memory) FirstPersonCamera(16.0f / 9.0f);
    const glm::vec3 Start = Camera->GetPosition();

    // No input: the camera stays where it is, with a view that can be used
    Camera->Update(1.0f / 60.0f);
    REQUIRE(Camera->GetPosition() == Start);
    const glm::mat4 ViewProjection = Camera->GetProjectionMatrix() * Camera->GetViewMatrix();
    for (int Column = 0; Column < 4; ++Column)
    {
        for (int Row = 0; Row < 4; ++Row)
        {
            REQUIRE(std::isfinite(ViewProjection[Column][Row]));
        }
    }
    std::destroy_at(Camera);
}
