#include "Components/Transform.h"
#include "DefaultPhysicsProvider.h"
#include "Physics.h"
#include "Strings/String.h"

#include <catch2/catch_all.hpp>
#include <memory>

// More tests that every physics provider must pass: a tick with more than one collision step, and
// changes to the scene while a body sleeps.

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

TEST_CASE("Provider: each bounce gives a contact event, in either collision step of a tick", "[physics][provider]")
{
    const std::shared_ptr<PhysicsProvider> Provider = GetProviderOrSkip();
    // The drop height sets the collision step of the 30 Hz tick in which the ball hits
    int32 Bounces = 0;
    int32 Missed = 0;
    for (int32 Drop = 0; Drop < 16; ++Drop)
    {
        Fling::EntityStorage Reg;
        Physics::InitWorld(Reg, Provider);
        AddFloor(Reg);
        const Fling::Entity Ball = AddBody(Reg, ColliderShape::Sphere, 2.0f + 0.05f * static_cast<float>(Drop));

        // Bullet multiplies the two restitutions, so the floor has one also
        for (const Fling::Entity Entity : Reg.View<RigidBody>())
        {
            Reg.Get<RigidBody>(Entity).m_Restitution = 1.0f;
        }

        float LastVelocity = 0.0f;
        for (int32 Tick = 0; Tick < 30; ++Tick)
        {
            Physics::Tick(Reg, 1.0f / 30.0f);
            const float Velocity = Reg.Get<RigidBody>(Ball).m_Velocity.y;

            // Only a hit of the floor turns a fall into a rise
            if (LastVelocity < -1.0f && Velocity > 1.0f)
            {
                ++Bounces;
                Missed += Reg.Singleton<ContactEvents>().m_Contacts.empty() ? 1 : 0;
            }
            LastVelocity = Velocity;
        }
    }

    INFO(Missed << " of " << Bounces << " bounces had no contact event");
    REQUIRE(Bounces > 0);
    REQUIRE(Missed == 0);
}

TEST_CASE("Provider: a body that slept through a gravity change uses the new gravity", "[physics][provider]")
{
    Fling::EntityStorage Reg;
    Physics::InitWorld(Reg, GetProviderOrSkip());
    AddFloor(Reg);
    const Fling::Entity Box = AddBody(Reg, ColliderShape::Box, 0.5f);

    // Long enough to fall asleep
    for (int32 Tick = 0; Tick < 300; ++Tick)
    {
        Physics::Tick(Reg, 1.0f / 60.0f);
    }

    Reg.Singleton<PhysicsSettings>().m_Gravity = glm::vec3(0.0f, 9.81f, 0.0f);
    for (int32 Tick = 0; Tick < 60; ++Tick)
    {
        Physics::Tick(Reg, 1.0f / 60.0f);
    }

    REQUIRE(Reg.Get<Transform>(Box).Position.y > 2.0f);
}

TEST_CASE("Provider: a body that passes close to another gives no contact event", "[physics][provider]")
{
    Fling::EntityStorage Reg;
    PhysicsSettings Settings;
    Settings.m_Gravity = glm::vec3(0.0f);
    Physics::InitWorld(Reg, GetProviderOrSkip(), Settings);
    AddFloor(Reg);

    // 1 cm above the floor, flying along it and very slowly toward it
    const Fling::Entity Ball = AddBody(Reg, ColliderShape::Sphere, 0.51f);
    Reg.Get<RigidBody>(Ball).m_Velocity = glm::vec3(3.0f, -0.01f, 0.0f);

    for (int32 Tick = 0; Tick < 30; ++Tick)
    {
        Physics::Tick(Reg, 1.0f / 60.0f);
        REQUIRE(Reg.Singleton<ContactEvents>().m_Contacts.empty());
    }
}
