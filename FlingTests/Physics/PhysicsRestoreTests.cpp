#include "Components/Transform.h"
#include "DefaultPhysicsProvider.h"
#include "Physics.h"
#include "Strings/String.h"

#include <catch2/catch_all.hpp>
#include <memory>
#include <vector>

// A restore that cannot work says so, and leaves the scene as it was

namespace
{
    using namespace Fling;

    constexpr float Dt = 1.0f / 60.0f;

    std::shared_ptr<PhysicsProvider> GetSavingProviderOrSkip()
    {
        if (Fling::String(DefaultPhysicsProviderName) == "None")
        {
            SKIP("FLING_PHYSICS_PROVIDER is None");
        }
        std::shared_ptr<PhysicsProvider> Provider = CreateDefaultPhysicsProvider();
        if (!HasCapability(Provider->GetCapabilities(), PhysicsCapability::SaveRestore))
        {
            SKIP("The provider cannot save and restore a scene");
        }
        return Provider;
    }

    Fling::Entity AddBox(Fling::EntityStorage& t_Reg, float t_X)
    {
        const Fling::Entity Box = t_Reg.Create();
        t_Reg.Add<Transform>(Box).Position = glm::vec3(t_X, 5.0f, 0.0f);
        t_Reg.Add<RigidBody>(Box).m_Mass = 1.0f;
        t_Reg.Add<Collider>(Box).m_Shape = ColliderShape::Box;
        return Box;
    }

    /** The height of every body in the scene. */
    std::vector<float> Heights(const Fling::EntityStorage& t_Reg)
    {
        std::vector<PhysicsBodyState> States;
        t_Reg.Singleton<PhysicsWorld>().m_Scene->ReadBodies(States, true);
        std::vector<float> Result;
        for (const PhysicsBodyState& State : States)
        {
            Result.push_back(State.m_Position.y);
        }
        return Result;
    }

    void TickFor(Fling::EntityStorage& t_Reg, int32 t_Ticks)
    {
        for (int32 i = 0; i < t_Ticks; ++i)
        {
            Physics::Tick(t_Reg, Dt);
        }
    }
} // namespace

TEST_CASE("Provider: a restore of an empty or cut snapshot fails", "[physics][provider]")
{
    Fling::EntityStorage Reg;
    Physics::InitWorld(Reg, GetSavingProviderOrSkip());
    AddBox(Reg, 0.0f);
    AddBox(Reg, 4.0f);
    TickFor(Reg, 10);

    PhysicsSnapshot Snapshot;
    REQUIRE(Physics::SaveState(Reg, Snapshot));
    TickFor(Reg, 10);
    const std::vector<float> Before = Heights(Reg);

    CHECK_FALSE(Physics::RestoreState(Reg, PhysicsSnapshot{}));
    CHECK(Heights(Reg) == Before);

    PhysicsSnapshot Cut = Snapshot;
    Cut.m_SceneState.resize(Cut.m_SceneState.size() - 1);
    CHECK_FALSE(Physics::RestoreState(Reg, Cut));
    CHECK(Heights(Reg) == Before);

    Cut.m_SceneState.resize(Snapshot.m_SceneState.size() / 2);
    CHECK_FALSE(Physics::RestoreState(Reg, Cut));
    CHECK(Heights(Reg) == Before);

    CHECK(Physics::RestoreState(Reg, Snapshot));
    CHECK(Heights(Reg) != Before);
}

TEST_CASE("Provider: a restore that has a destroyed body changes nothing", "[physics][provider]")
{
    Fling::EntityStorage Reg;
    Physics::InitWorld(Reg, GetSavingProviderOrSkip());
    // Jolt saves the body of the newest entity first, so the destroyed one is after the other
    const Fling::Entity First = AddBox(Reg, 0.0f);
    AddBox(Reg, 4.0f);
    TickFor(Reg, 10);

    PhysicsSnapshot Snapshot;
    REQUIRE(Physics::SaveState(Reg, Snapshot));

    Reg.Destroy(First);
    TickFor(Reg, 10);
    const std::vector<float> Before = Heights(Reg);

    CHECK_FALSE(Physics::RestoreState(Reg, Snapshot));
    CHECK(Heights(Reg) == Before);
}
