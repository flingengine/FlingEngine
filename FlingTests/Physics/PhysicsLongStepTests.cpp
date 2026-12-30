#include "Components/Transform.h"
#include "DefaultPhysicsProvider.h"
#include "Physics.h"
#include "Strings/String.h"

#include <catch2/catch_all.hpp>

// A step of one second (--sim-hz 1) has 60 collision steps. Every provider must finish it.

TEST_CASE("Physics: a one second step with many workers finishes", "[Physics]")
{
    using namespace Fling;

    if (String(DefaultPhysicsProviderName) == "None")
    {
        SKIP("FLING_PHYSICS_PROVIDER is None");
    }

    Fling::EntityStorage Reg;
    PhysicsSettings Settings;
    Settings.m_WorkerThreadCount = 31;
    Physics::InitWorld(Reg, CreateDefaultPhysicsProvider(), Settings);

    const Fling::Entity Box = Reg.Create();
    Reg.Add<Transform>(Box);
    Reg.Add<RigidBody>(Box).m_Mass = 1.0f;
    Reg.Add<Collider>(Box).m_Shape = ColliderShape::Box;

    Physics::Tick(Reg, 1.0f);
    Physics::Tick(Reg, 1.0f);

    // It fell for two seconds
    CHECK(Reg.Get<Transform>(Box).Position.y < -10.0f);

    Physics::ShutdownWorld(Reg);
}
