#include "Components/Transform.h"
#include "DefaultPhysicsProvider.h"
#include "Physics.h"
#include "Strings/String.h"

#include <catch2/catch_all.hpp>
#include <vector>

// [Physics] MaxContactConstraints: how many pairs of touching bodies a step can solve

using namespace Fling;

namespace
{
    /** Drop a grid of boxes that touch only the floor, and return their positions. t_OutContacts: of the last step. */
    std::vector<glm::vec3>
    DropBoxes(const uint32 t_PerSide, const uint32 t_MaxContacts, const uint32 t_Workers, size_t& t_OutContacts)
    {
        EntityStorage Reg;
        PhysicsSettings Settings;
        Settings.m_MaxContactConstraints = t_MaxContacts;
        Settings.m_WorkerThreadCount = t_Workers;
        Physics::InitWorld(Reg, CreateDefaultPhysicsProvider(), Settings);

        const auto AddBox = [&Reg](const glm::vec3& t_Position, const glm::vec3& t_Scale, const float t_Mass)
        {
            const Entity Box = Reg.Create();
            Transform& Trans = Reg.Add<Transform>(Box);
            Trans.Position = t_Position;
            Trans.Scale = t_Scale;
            Reg.Add<RigidBody>(Box).m_Mass = t_Mass;
            Reg.Add<Collider>(Box).m_Shape = ColliderShape::Box;
            return Box;
        };
        AddBox(glm::vec3(0.0f, -0.5f, 0.0f), glm::vec3(1000.0f, 1.0f, 1000.0f), 0.0f);
        std::vector<Entity> Boxes;
        const float Half = static_cast<float>(t_PerSide);
        for (uint32 x = 0; x < t_PerSide; ++x)
        {
            for (uint32 z = 0; z < t_PerSide; ++z)
            {
                Boxes.push_back(
                    AddBox(glm::vec3(2.0f * static_cast<float>(x) - Half, 0.5f, 2.0f * static_cast<float>(z) - Half),
                           glm::vec3(1.0f),
                           1.0f));
            }
        }

        for (uint32 i = 0; i < 5; ++i)
        {
            Physics::Tick(Reg, 1.0f / 60.0f);
        }
        t_OutContacts = Reg.Singleton<ContactEvents>().m_Contacts.size();

        std::vector<glm::vec3> Positions;
        for (const Entity Box : Boxes)
        {
            Positions.push_back(Reg.Get<Transform>(Box).Position);
        }
        Physics::ShutdownWorld(Reg);
        return Positions;
    }
} // namespace

TEST_CASE("Physics: a raised contact limit solves more contacts than the default, the same with workers", "[Physics]")
{
    if (String(DefaultPhysicsProviderName) != "Jolt")
    {
        SKIP("Only Jolt has a contact limit");
    }

#ifdef NDEBUG
    constexpr uint32 PerSide = 110;
    static_assert(PerSide * PerSide > DefaultMaxContactConstraints);
#else
    // A build with no optimization takes too long for more boxes than the default limit
    constexpr uint32 PerSide = 20;
#endif
    constexpr size_t Boxes = PerSide * PerSide;

    size_t Contacts = 0;
    const std::vector<glm::vec3> Alone = DropBoxes(PerSide, 32768, 0, Contacts);
    CHECK(Contacts == Boxes);
    const std::vector<glm::vec3> WithWorkers = DropBoxes(PerSide, 32768, 3, Contacts);
    CHECK(Contacts == Boxes);
    CHECK((Alone == WithWorkers));
}

TEST_CASE("Physics: the contact limit of the settings reaches the provider", "[Physics]")
{
    if (String(DefaultPhysicsProviderName) != "Jolt")
    {
        SKIP("Only Jolt has a contact limit");
    }
#ifndef NDEBUG
    SKIP("Jolt stops a debug build at an assert when a step goes over the limit");
#endif

    const auto Lowest = [](const std::vector<glm::vec3>& t_Positions)
    {
        float Low = 0.5f;
        for (const glm::vec3& Each : t_Positions)
        {
            Low = Math::Min(Low, Each.y);
        }
        return Low;
    };

    size_t Contacts = 0;
    // 400 boxes: with a limit of 16, most of them fall into the floor
    const float Limited = Lowest(DropBoxes(20, 16, 0, Contacts));
    const float Enough = Lowest(DropBoxes(20, 512, 0, Contacts));
    CHECK(Contacts == 400);
    CHECK(Limited < Enough - 0.01f);
}
