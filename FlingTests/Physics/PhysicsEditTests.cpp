#include "Components/Transform.h"
#include "DefaultPhysicsProvider.h"
#include "Ecs/ModuleRegistration.h"
#include "Ecs/RegisterEngine.h"
#include "Ecs/SystemRegistry.h"
#include "Ecs/TypeRegistry.h"
#include "Physics.h"
#include "PhysicsComponents.h"

#include <catch2/catch_all.hpp>

#if WITH_DEV_TOOLS
#include "Ecs/WorldEdit.h"

// An edit from outside (remote control) of an entity that has a physics body

TEST_CASE("Physics: an edit moves the body, not only the Transform", "[physics][worldedit]")
{
    using namespace Fling;
    SystemRegistry Systems;
    ModuleRegistration Modules(Systems);
    RegisterEngine(Modules);
    RegisterPhysics(Modules);
    const TypeRegistry Types = TypeRegistry::Build(Modules);
    EntityStorage Storage;
    Physics::InitWorld(Storage, CreateDefaultPhysicsProvider());

    const auto Edit = [&](const char* t_Text)
    {
        const WorldEditResult Result = ApplyWorldEdit(Storage, Types, Json::Parse(t_Text));
        INFO(Result.Error);
        REQUIRE(Result.Ok);
        return Result.Target;
    };
    const auto Run = [&](const int t_Ticks)
    {
        for (int i = 0; i < t_Ticks; ++i)
        {
            Physics::Tick(Storage, 1.0f / 60.0f);
        }
    };
    const Entity Floor = Edit(R"({"op":"spawn","name":"Floor","components":{"Transform":{"position":[0,-1,0]},
        "RigidBody":{"mass":0},"Collider":{"halfExtents":[5,1,5]}}})");
    const Entity Ball = Edit(R"({"op":"spawn","name":"Ball","components":{"Transform":{"position":[0,0.5,0]},
        "RigidBody":{"mass":1},"Collider":{"shape":"sphere","radius":0.5}}})");
    Run(120);
    REQUIRE(Storage.Get<Transform>(Ball).Position.y == Catch::Approx(0.5f).margin(0.05));

    // A body that moves: it falls from the new place to the floor
    Edit(R"({"op":"set","entity":"Ball","components":{"Transform":{"position":[2,3,0]}}})");
    Run(1);
    REQUIRE(Storage.Get<Transform>(Ball).Position.x == Catch::Approx(2.0f));
    REQUIRE(Storage.Get<Transform>(Ball).Position.y == Catch::Approx(3.0f).margin(0.05));
    Run(240);
    REQUIRE(Storage.Get<Transform>(Ball).Position.y == Catch::Approx(0.5f).margin(0.05));

    // A static body: its collider goes with it, and the ball that rested on it falls after it
    Edit(R"({"op":"set","entity":"Floor","components":{"Transform":{"position":[0,-3,0]}}})");
    Run(240);
    REQUIRE(Storage.Get<Transform>(Floor).Position.y == -3.0f);
    REQUIRE(Storage.Get<Transform>(Ball).Position.y == Catch::Approx(-1.5f).margin(0.05));

    // The shape and the mass count too: a ball of twice the size rests higher
    Edit(R"({"op":"set","entity":"Ball","components":{"Collider":{"radius":1}}})");
    Run(240);
    REQUIRE(Storage.Get<Transform>(Ball).Position.y == Catch::Approx(-1.0f).margin(0.05));

    // One body for each entity: the old ones are gone
    REQUIRE(Storage.Singleton<PhysicsWorld>().m_Bodies.size() == 2);
}
#endif // WITH_DEV_TOOLS
