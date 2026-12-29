#include "Components/Transform.h"
#include "DefaultPhysicsProvider.h"
#include "Physics.h"
#include "Strings/String.h"

#include <catch2/catch_all.hpp>
#include <memory>

// More tests that every physics provider must pass: changes to the scene while
// a body sleeps.

namespace
{
    using namespace Fling;

    std::shared_ptr<PhysicsProvider> GetProviderOrSkip()
    {
        if (Fling::String(DefaultPhysicsProviderName) == "None")
        {
            SKIP("FLING_PHYSICS_PROVIDER is None");
        }
        return CreateDefaultPhysicsProvider();
    }

    /** A static floor whose top is at y = 0. */
    void AddFloor(Fling::EntityStorage& t_Reg)
    {
        const Fling::Entity Floor = t_Reg.Create();
        Transform& Trans = t_Reg.Add<Transform>(Floor);
        Trans.Position = glm::vec3(0.0f, -0.5f, 0.0f);
        Trans.Scale = glm::vec3(40.0f, 1.0f, 40.0f);
        t_Reg.Add<RigidBody>(Floor).m_Mass = 0.0f;
        t_Reg.Add<Collider>(Floor).m_Shape = ColliderShape::Box;
    }

    Fling::Entity AddBody(Fling::EntityStorage& t_Reg, ColliderShape t_Shape, float t_Height)
    {
        const Fling::Entity Entity = t_Reg.Create();
        t_Reg.Add<Transform>(Entity).Position = glm::vec3(0.0f, t_Height, 0.0f);
        t_Reg.Add<RigidBody>(Entity).m_Mass = 1.0f;
        t_Reg.Add<Collider>(Entity).m_Shape = t_Shape;
        return Entity;
    }
} // namespace

TEST_CASE("Provider: a body that slept through a gravity change uses the new gravity", "[physics][provider]")
{
    Fling::EntityStorage Reg;
    Physics::InitWorld(Reg, GetProviderOrSkip());
    AddFloor(Reg);
    const Fling::Entity Box = AddBody(Reg, ColliderShape::Box, 0.5f);

    // Long enough to fall asleep
    for (int Tick = 0; Tick < 300; ++Tick)
    {
        Physics::Tick(Reg, 1.0f / 60.0f);
    }

    Reg.Singleton<PhysicsSettings>().m_Gravity = glm::vec3(0.0f, 9.81f, 0.0f);
    Physics::Tick(Reg, 1.0f / 60.0f);

    // A very small push wakes it
    Physics::ApplyImpulse(Reg, Box, glm::vec3(0.001f, 0.0f, 0.0f));
    for (int Tick = 0; Tick < 60; ++Tick)
    {
        Physics::Tick(Reg, 1.0f / 60.0f);
    }

    REQUIRE(Reg.Get<Transform>(Box).Position.y > 2.0f);
}
