#include "Components/Transform.h"
#include "DebugDraw.h"
#if WITH_DEBUG_DRAW

#include "Ecs/SystemRegistry.h"
#include "Ecs/SystemRunner.h"
#include "PhysicsComponents.h"
#include "Systems/DrawCollidersSystem.h"
#include "Systems/TransformSystem.h"

#include <catch2/catch_all.hpp>
#include <chrono>
#include <memory>

using namespace Fling;

namespace
{
    /** A world with only Engine.Transform and Physics.DrawColliders. Nothing takes the lines, so the test does. */
    struct DrawHarness
    {
        EntityStorage Storage;
        SystemRegistry Systems;
        std::unique_ptr<SystemRunner> Runner;

        DrawHarness()
        {
            Systems.Add<TransformSystem>();
            Systems.Add<DrawCollidersSystem>();
            ScheduleResult Schedule = Systems.BuildSchedule();
            REQUIRE(Schedule.ErrorReport() == "");
            SystemRunnerConfig Config;
            Config.OneTickPerFrame = true;
            Runner = std::make_unique<SystemRunner>(Systems, std::move(Schedule.Value), Storage, Config);
            Runner->Create();
        }

        ~DrawHarness() { Runner->Destroy(); }

        /** The lines of one frame. */
        std::vector<DebugLine> Frame(WorldRole t_Role)
        {
            Storage.Singleton<DebugLines>().Lines.clear();
            Runner->RunFrame(std::chrono::milliseconds(16), t_Role);
            return Storage.Singleton<DebugLines>().Lines;
        }

        Entity Add(ColliderShape t_Shape, const glm::vec3& t_Position, const glm::vec3& t_Scale)
        {
            const Entity Made = Storage.Create();
            Transform& Trans = Storage.Add<Transform>(Made);
            Trans.Position = t_Position;
            Trans.Scale = t_Scale;
            Storage.Add<Collider>(Made).m_Shape = t_Shape;
            return Made;
        }
    };
} // namespace

TEST_CASE("Physics.DrawColliders draws only while the setting is on", "[physics][debugdraw]")
{
    DrawHarness World;
    World.Add(ColliderShape::Box, glm::vec3(0.0f), glm::vec3(1.0f));
    REQUIRE(World.Frame(WorldRole::Play).empty());
    World.Storage.Singleton<DebugDrawSettings>().Colliders = true;
    REQUIRE(World.Frame(WorldRole::Play).size() == 12);
    World.Storage.Singleton<DebugDrawSettings>().Colliders = false;
    REQUIRE(World.Frame(WorldRole::Play).empty());
}

TEST_CASE("Physics.DrawColliders draws the selected entity when the setting is off", "[physics][debugdraw]")
{
    DrawHarness World;
    const Entity Box = World.Add(ColliderShape::Box, glm::vec3(0.0f), glm::vec3(1.0f));
    World.Add(ColliderShape::Sphere, glm::vec3(5.0f), glm::vec3(1.0f));
    const Entity NoCollider = World.Storage.Create();
    World.Storage.Add<Transform>(NoCollider);
    DebugDrawSettings& Settings = World.Storage.Singleton<DebugDrawSettings>();

    Settings.Selected = NoCollider;
    REQUIRE(World.Frame(WorldRole::Edit).empty());

    Settings.Selected = Box;
    REQUIRE(World.Frame(WorldRole::Play).size() == 12);
    const std::vector<DebugLine> Alone = World.Frame(WorldRole::Edit);
    REQUIRE(Alone.size() == 12);
    REQUIRE(Alone[0].Color == DebugDraw::SelectedColor);
    REQUIRE(Alone[0].HiddenOpacity == 0.0f);

    // With every collider: once, and last
    Settings.Colliders = true;
    const std::vector<DebugLine> All = World.Frame(WorldRole::Edit);
    REQUIRE(All.size() == 3 * DebugDraw::CircleSegments + 12);
    REQUIRE(All.front().Color != DebugDraw::SelectedColor);
    REQUIRE(All.back().Color == DebugDraw::SelectedColor);

    // A selection that is gone
    Settings.Colliders = false;
    World.Storage.Destroy(Box);
    REQUIRE(World.Frame(WorldRole::Edit).empty());
}

TEST_CASE("Physics.DrawColliders draws in edit, with no mesh and before the first tick", "[physics][debugdraw]")
{
    DrawHarness World;
    World.Storage.Singleton<DebugDrawSettings>().Colliders = true;
    const Entity Box = World.Add(ColliderShape::Box, glm::vec3(5.0f, 0.0f, 0.0f), glm::vec3(2.0f, 1.0f, 1.0f));
    World.Storage.Get<Collider>(Box).m_HalfExtents = glm::vec3(1.0f);

    const std::vector<DebugLine> Lines = World.Frame(WorldRole::Edit);
    REQUIRE(Lines.size() == 12);
    for (const DebugLine& Edge : Lines)
    {
        REQUIRE(glm::abs(Edge.From - glm::vec3(5.0f, 0.0f, 0.0f)) == glm::vec3(2.0f, 1.0f, 1.0f));
    }
}

TEST_CASE("Physics.DrawColliders draws a sphere with the radius that physics uses", "[physics][debugdraw]")
{
    DrawHarness World;
    World.Storage.Singleton<DebugDrawSettings>().Colliders = true;
    const Entity Ball = World.Add(ColliderShape::Sphere, glm::vec3(0.0f), glm::vec3(1.0f, 2.0f, 1.0f));
    World.Storage.Get<Collider>(Ball).m_Radius = 0.75f;

    const std::vector<DebugLine> Lines = World.Frame(WorldRole::Play);
    REQUIRE(Lines.size() == 3 * DebugDraw::CircleSegments);
    REQUIRE(glm::length(Lines[0].From) == Catch::Approx(1.5f));
}

#endif // WITH_DEBUG_DRAW
