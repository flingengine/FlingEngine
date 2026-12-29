#include "Components/Transform.h"
#include "DefaultPhysicsProvider.h"
#include "Physics.h"
#include "Strings/String.h"

#include <catch2/catch_all.hpp>

// A sleeping body must fall when the body that holds it goes away

TEST_CASE("Physics: Jolt wakes a sleeping body when its support is destroyed", "[Physics]")
{
    using namespace Fling;

    if (String(DefaultPhysicsProviderName) != "Jolt")
    {
        SKIP("Tests the Jolt provider");
    }

    constexpr float Dt = 1.0f / 60.0f;
    Fling::EntityStorage Reg;
    Physics::InitWorld(Reg, CreateDefaultPhysicsProvider(), PhysicsSettings{});

    auto AddBox = [&Reg](const glm::vec3& t_Position, const glm::vec3& t_Scale, float t_Mass)
    {
        const Fling::Entity Box = Reg.Create();
        Transform& Trans = Reg.Add<Transform>(Box);
        Trans.Position = t_Position;
        Trans.Scale = t_Scale;
        Reg.Add<RigidBody>(Box).m_Mass = t_Mass;
        Reg.Add<Collider>(Box).m_Shape = ColliderShape::Box;
        return Box;
    };
    AddBox(glm::vec3(0.0f, -0.5f, 0.0f), glm::vec3(20.0f, 1.0f, 20.0f), 0.0f);
    const Fling::Entity Support = AddBox(glm::vec3(0.0f, 0.5f, 0.0f), glm::vec3(1.0f), 1.0f);
    const Fling::Entity Top = AddBox(glm::vec3(0.0f, 1.5f, 0.0f), glm::vec3(1.0f), 1.0f);

    // Long enough to fall asleep
    for (int i = 0; i < 300; ++i)
    {
        Physics::Tick(Reg, Dt);
    }
    REQUIRE(Reg.Get<Transform>(Top).Position.y == Catch::Approx(1.5f).margin(0.05f));

    Reg.Destroy(Support);
    for (int i = 0; i < 120; ++i)
    {
        Physics::Tick(Reg, Dt);
    }

    CHECK(Reg.Get<Transform>(Top).Position.y == Catch::Approx(0.5f).margin(0.05f));

    Physics::ShutdownWorld(Reg);
}
