#include "Components/Transform.h"
#include "DefaultPhysicsProvider.h"
#include "Ecs/ModuleRegistration.h"
#include "Ecs/RegisterEngine.h"
#include "Ecs/SystemBase.h"
#include "Ecs/SystemRegistry.h"
#include "Ecs/SystemRunner.h"
#include "Game.h"
#include "Json.h"
#include "Physics.h"
#include "Strings/String.h"
#include "Threading/ThreadManager.h"
#include "TransformUtil.h"
#include "World.h"

#include <bit>
#include <catch2/catch_all.hpp>
#include <memory>

using Fling::String;
using Fling::StringView;

// Tests that every physics provider must pass. They run against the provider of
// this build (FLING_PHYSICS_PROVIDER). A provider for another library (for
// example one that a game brings) can run the same checks: change
// CreateDefaultPhysicsProvider below to its factory.

namespace
{
    using namespace Fling;

    constexpr float Dt = 1.0f / 60.0f;

    /** Skip the test when this build has no physics library (FLING_PHYSICS_PROVIDER=None). */
    std::shared_ptr<PhysicsProvider> GetProviderOrSkip()
    {
        if (String(DefaultPhysicsProviderName) == "None")
        {
            SKIP("FLING_PHYSICS_PROVIDER is None");
        }
        return CreateDefaultPhysicsProvider();
    }

    PhysicsSettings WithWorkers(uint32 t_WorkerCount)
    {
        PhysicsSettings Settings;
        Settings.m_WorkerThreadCount = t_WorkerCount;
        return Settings;
    }

    /** The contacts of the last tick, as plain values that can be compared. */
    std::vector<std::pair<Fling::Entity, Fling::Entity>> ContactPairs(const Fling::EntityStorage& t_Reg)
    {
        std::vector<std::pair<Fling::Entity, Fling::Entity>> Pairs;
        for (const ContactEvent& Event : t_Reg.Singleton<ContactEvents>().m_Contacts)
        {
            Pairs.emplace_back(Event.m_A, Event.m_B);
        }
        return Pairs;
    }

    /** A static floor whose top is at y = 0. */
    Fling::Entity AddFloor(Fling::EntityStorage& t_Reg)
    {
        const Fling::Entity Floor = t_Reg.Create();
        Transform& Trans = t_Reg.Add<Transform>(Floor);
        Trans.Position = glm::vec3(0.0f, -0.05f, 0.0f);
        Trans.Scale = glm::vec3(40.0f, 0.1f, 40.0f);
        t_Reg.Add<RigidBody>(Floor).m_Mass = 0.0f;
        t_Reg.Add<Collider>(Floor).m_Shape = ColliderShape::Box;
        return Floor;
    }

    Fling::Entity AddBody(Fling::EntityStorage& t_Reg, ColliderShape t_Shape, const glm::vec3& t_Pos, float t_Mass)
    {
        const Fling::Entity Entity = t_Reg.Create();
        t_Reg.Add<Transform>(Entity).Position = t_Pos;
        t_Reg.Add<RigidBody>(Entity).m_Mass = t_Mass;
        t_Reg.Add<Collider>(Entity).m_Shape = t_Shape;
        return Entity;
    }

    void TickFor(Fling::EntityStorage& t_Reg, int t_Ticks)
    {
        for (int i = 0; i < t_Ticks; ++i)
        {
            Physics::Tick(t_Reg, Dt);
        }
    }

    bool HasContact(const Fling::EntityStorage& t_Reg, Fling::Entity t_A, Fling::Entity t_B)
    {
        for (const ContactEvent& Event : t_Reg.Singleton<ContactEvents>().m_Contacts)
        {
            const Fling::Entity EventA = Event.m_A;
            const Fling::Entity EventB = Event.m_B;
            if ((EventA == t_A && EventB == t_B) || (EventA == t_B && EventB == t_A))
            {
                return true;
            }
        }
        return false;
    }

    /** The physics test level: a floor, a ball, and a pyramid of 6 cubes. Every rotation is zero. */
    void BuildPyramidScene(Fling::EntityStorage& t_Reg)
    {
        AddFloor(t_Reg);
        const Fling::Entity Ball = AddBody(t_Reg, ColliderShape::Sphere, glm::vec3(-8.0f, 0.5f, 0.0f), 5.0f);
        t_Reg.Get<RigidBody>(Ball).m_Velocity = glm::vec3(6.0f, 0.0f, 0.0f);

        int Row = 0;
        for (const int Count : {3, 2, 1})
        {
            for (int k = 0; k < Count; ++k)
            {
                const float Z = (static_cast<float>(k) - static_cast<float>(Count - 1) * 0.5f) * 1.02f;
                AddBody(t_Reg, ColliderShape::Box, glm::vec3(4.0f, 0.5f + static_cast<float>(Row), Z), 1.0f);
            }
            ++Row;
        }
    }

    /**
     * Boxes dropped onto the floor at odd angles, so they land on edges and corners and
     * tumble. The angles go through TransformUtil::FromEulerDegrees (SimMath), as a level's do.
     */
    void BuildTumblingScene(Fling::EntityStorage& t_Reg)
    {
        AddFloor(t_Reg);
        for (int k = 0; k < 6; ++k)
        {
            const float F = static_cast<float>(k);
            const Fling::Entity Box =
                AddBody(t_Reg, ColliderShape::Box, glm::vec3(-3.0f + 1.3f * F, 2.0f + 0.9f * F, 0.4f * F), 1.0f);
            t_Reg.Get<Transform>(Box).Rotation =
                Fling::TransformUtil::FromEulerDegrees(glm::vec3(17.0f + 23.0f * F, 31.0f * F, 7.0f + 41.0f * F));
            t_Reg.Get<RigidBody>(Box).m_AngularVelocity = glm::vec3(0.3f * F, -0.2f, 0.1f * F);
        }
    }

    /**
     * A hash of the bits of every position and velocity, in entity order, and of every rotation
     * with t_WithRotation (the pyramid scene's saved hash was made without them).
     */
    uint64 HashBodies(Fling::EntityStorage& t_Reg, const bool t_WithRotation = false)
    {
        uint64 Hash = 14695981039346656037ull;
        auto Mix = [&Hash](float t_Value)
        {
            const uint32 Bits = std::bit_cast<uint32>(t_Value);
            for (int i = 0; i < 4; ++i)
            {
                Hash ^= (Bits >> (i * 8)) & 0xFFu;
                Hash *= 1099511628211ull;
            }
        };

        auto View = t_Reg.View<Transform, RigidBody>();
        std::vector<Fling::Entity> Entities(View.begin(), View.end());
        std::sort(Entities.begin(), Entities.end());
        for (const Fling::Entity Entity : Entities)
        {
            const Transform& Trans = t_Reg.Get<Transform>(Entity);
            const RigidBody& Body = t_Reg.Get<RigidBody>(Entity);
            for (int a = 0; a < 3; ++a)
            {
                Mix(Trans.Position[a]);
                Mix(Body.m_Velocity[a]);
                Mix(Body.m_AngularVelocity[a]);
            }
            for (int a = 0; t_WithRotation && a < 4; ++a)
            {
                Mix(Trans.Rotation[a]);
            }
        }
        return Hash;
    }
} // namespace

TEST_CASE("Provider: sphere falls and rests on a static floor", "[physics][provider]")
{
    Fling::EntityStorage Reg;
    Physics::InitWorld(Reg, GetProviderOrSkip());

    const Fling::Entity Floor = AddFloor(Reg);
    const Fling::Entity Ball = AddBody(Reg, ColliderShape::Sphere, glm::vec3(0.0f, 3.0f, 0.0f), 1.0f);

    Physics::Tick(Reg, Dt);
    REQUIRE(Reg.Has<PhysicsBody>(Ball));
    REQUIRE(Reg.Has<PhysicsBody>(Floor));
    REQUIRE(Physics::GetBodyCount(Reg) == 2);

    // It falls first
    TickFor(Reg, 10);
    REQUIRE(Reg.Get<Transform>(Ball).Position.y < 3.0f);
    REQUIRE(Reg.Get<RigidBody>(Ball).m_Velocity.y < 0.0f);

    // Then it touches the floor
    bool bTouched = false;
    for (int i = 0; i < 240; ++i)
    {
        Physics::Tick(Reg, Dt);
        bTouched = bTouched || HasContact(Reg, Ball, Floor);
    }
    REQUIRE(bTouched);

    // And it rests on top of the floor (radius 0.5) and does not fall through
    REQUIRE(Reg.Get<Transform>(Ball).Position.y == Catch::Approx(0.5f).margin(0.05f));

    // A static body never moves
    REQUIRE(Reg.Get<Transform>(Floor).Position.y == Catch::Approx(-0.05f));
}

TEST_CASE("Provider: impulse changes velocity by impulse / mass", "[physics][provider]")
{
    Fling::EntityStorage Reg;
    Physics::InitWorld(Reg, GetProviderOrSkip());
    Reg.Singleton<PhysicsSettings>().m_Gravity = glm::vec3(0.0f);

    const Fling::Entity Box = AddBody(Reg, ColliderShape::Box, glm::vec3(0.0f), 2.0f);

    Physics::ApplyImpulse(Reg, Box, glm::vec3(4.0f, 0.0f, 0.0f));
    Physics::Tick(Reg, Dt);

    REQUIRE(Reg.Singleton<PhysicsCommands>().Requests.empty());
    const glm::vec3 Vel = Reg.Get<RigidBody>(Box).m_Velocity;
    REQUIRE(Vel.x == Catch::Approx(2.0f).epsilon(1e-3));
    REQUIRE(Vel.y == Catch::Approx(0.0f).margin(1e-4f));
    REQUIRE(Reg.Get<Transform>(Box).Position.x == Catch::Approx(2.0f * Dt).epsilon(1e-3));

    // SetLinearVelocity replaces the velocity
    Physics::SetLinearVelocity(Reg, Box, glm::vec3(0.0f, 0.0f, -1.0f));
    Physics::Tick(Reg, Dt);
    REQUIRE(Reg.Get<RigidBody>(Box).m_Velocity.x == Catch::Approx(0.0f).margin(1e-4f));
    REQUIRE(Reg.Get<RigidBody>(Box).m_Velocity.z == Catch::Approx(-1.0f).epsilon(1e-3));
}

TEST_CASE("Provider: force acts for one tick", "[physics][provider]")
{
    Fling::EntityStorage Reg;
    Physics::InitWorld(Reg, GetProviderOrSkip());
    Reg.Singleton<PhysicsSettings>().m_Gravity = glm::vec3(0.0f);

    const Fling::Entity Box = AddBody(Reg, ColliderShape::Box, glm::vec3(0.0f), 1.0f);
    Physics::Tick(Reg, Dt);

    // 60 N on 1 kg for one 1/60 s tick adds 1 m/s
    Physics::ApplyForce(Reg, Box, glm::vec3(0.0f, 60.0f, 0.0f));
    Physics::Tick(Reg, Dt);
    REQUIRE(Reg.Get<RigidBody>(Box).m_Velocity.y == Catch::Approx(1.0f).epsilon(1e-3));

    // The force is not kept for the next tick
    Physics::Tick(Reg, Dt);
    REQUIRE(Reg.Get<RigidBody>(Box).m_Velocity.y == Catch::Approx(1.0f).epsilon(1e-3));
}

TEST_CASE("Provider: start velocity and rotation come from the components", "[physics][provider]")
{
    Fling::EntityStorage Reg;
    Physics::InitWorld(Reg, GetProviderOrSkip());
    Reg.Singleton<PhysicsSettings>().m_Gravity = glm::vec3(0.0f);

    const Fling::Entity Box = AddBody(Reg, ColliderShape::Box, glm::vec3(0.0f), 1.0f);
    Reg.Get<Transform>(Box).Rotation = Fling::TransformUtil::FromEulerDegrees(glm::vec3(10.0f, 30.0f, 20.0f));
    Reg.Get<RigidBody>(Box).m_Velocity = glm::vec3(0.0f, 0.0f, 3.0f);

    Physics::Tick(Reg, Dt);

    const Transform& Trans = Reg.Get<Transform>(Box);
    REQUIRE(Trans.Position.z == Catch::Approx(3.0f * Dt).epsilon(1e-3));
    REQUIRE(Fling::TransformUtil::ToEulerDegrees(Trans.Rotation).x == Catch::Approx(10.0f).margin(0.01f));
    REQUIRE(Fling::TransformUtil::ToEulerDegrees(Trans.Rotation).y == Catch::Approx(30.0f).margin(0.01f));
    REQUIRE(Fling::TransformUtil::ToEulerDegrees(Trans.Rotation).z == Catch::Approx(20.0f).margin(0.01f));
}

TEST_CASE("Provider: sphere rolls into a cube and pushes it", "[physics][provider]")
{
    Fling::EntityStorage Reg;
    Physics::InitWorld(Reg, GetProviderOrSkip());

    AddFloor(Reg);
    const Fling::Entity Ball = AddBody(Reg, ColliderShape::Sphere, glm::vec3(-3.0f, 0.5f, 0.0f), 5.0f);
    const Fling::Entity Cube = AddBody(Reg, ColliderShape::Box, glm::vec3(1.0f, 0.5f, 0.0f), 1.0f);
    Reg.Get<RigidBody>(Ball).m_Velocity = glm::vec3(6.0f, 0.0f, 0.0f);

    bool bHit = false;
    for (int i = 0; i < 120; ++i)
    {
        Physics::Tick(Reg, Dt);
        bHit = bHit || HasContact(Reg, Ball, Cube);
    }

    REQUIRE(bHit);
    REQUIRE(Reg.Get<Transform>(Cube).Position.x > 1.5f);
}

TEST_CASE("Provider: destroyed bodies leave the scene", "[physics][provider]")
{
    Fling::EntityStorage Reg;
    Physics::InitWorld(Reg, GetProviderOrSkip());

    AddFloor(Reg);
    const Fling::Entity Ball = AddBody(Reg, ColliderShape::Sphere, glm::vec3(0.0f, 2.0f, 0.0f), 1.0f);
    TickFor(Reg, 5);
    REQUIRE(Physics::GetBodyCount(Reg) == 2);

    Physics::ApplyImpulse(Reg, Ball, glm::vec3(1.0f));
    Reg.Destroy(Ball);
    TickFor(Reg, 5);
    REQUIRE(Physics::GetBodyCount(Reg) == 1);

    Reg.Clear();
    TickFor(Reg, 5);
    REQUIRE(Physics::GetBodyCount(Reg) == 0);
}

TEST_CASE("Provider: scenes of two registries are separate", "[physics][provider]")
{
    const std::shared_ptr<PhysicsProvider> Provider = GetProviderOrSkip();

    Fling::EntityStorage RegA;
    Fling::EntityStorage RegB;
    Physics::InitWorld(RegA, Provider);
    Physics::InitWorld(RegB, Provider);
    RegB.Singleton<PhysicsSettings>().m_Gravity = glm::vec3(0.0f);

    const Fling::Entity BallA = AddBody(RegA, ColliderShape::Sphere, glm::vec3(0.0f, 5.0f, 0.0f), 1.0f);
    const Fling::Entity BallB = AddBody(RegB, ColliderShape::Sphere, glm::vec3(0.0f, 5.0f, 0.0f), 1.0f);

    for (int i = 0; i < 30; ++i)
    {
        Physics::Tick(RegA, Dt);
        Physics::Tick(RegB, Dt);
    }

    REQUIRE(RegA.Get<Transform>(BallA).Position.y < 4.5f);
    REQUIRE(RegB.Get<Transform>(BallB).Position.y == Catch::Approx(5.0f));
    REQUIRE(Physics::GetBodyCount(RegA) == 1);
    REQUIRE(Physics::GetBodyCount(RegB) == 1);
}

TEST_CASE("Provider: the same inputs give the same bits", "[physics][provider][determinism]")
{
    const std::shared_ptr<PhysicsProvider> Provider = GetProviderOrSkip();
    if (!HasCapability(Provider->GetCapabilities(), PhysicsCapability::Deterministic))
    {
        SKIP("The provider is not deterministic");
    }

    Fling::EntityStorage RegA;
    Fling::EntityStorage RegB;
    Physics::InitWorld(RegA, Provider);
    Physics::InitWorld(RegB, Provider);
    BuildPyramidScene(RegA);
    BuildPyramidScene(RegB);

    for (int i = 0; i < 240; ++i)
    {
        Physics::Tick(RegA, Dt);
        Physics::Tick(RegB, Dt);
        REQUIRE(HashBodies(RegA) == HashBodies(RegB));
    }
}

TEST_CASE("Provider: a 30 Hz tick moves a body as two 60 Hz ticks", "[physics][provider]")
{
    // The provider splits the 1/30 s step into two collision steps of 1/60 s. With one
    // step of 1/30 s the falling body would be about 8 cm lower after one second.
    const std::shared_ptr<PhysicsProvider> Provider = GetProviderOrSkip();
    Fling::EntityStorage At30;
    Fling::EntityStorage At60;
    Physics::InitWorld(At30, Provider);
    Physics::InitWorld(At60, Provider);
    const Fling::Entity Falling30 = AddBody(At30, ColliderShape::Sphere, glm::vec3(0.0f, 10.0f, 0.0f), 1.0f);
    const Fling::Entity Falling60 = AddBody(At60, ColliderShape::Sphere, glm::vec3(0.0f, 10.0f, 0.0f), 1.0f);
    for (int Tick = 0; Tick < 30; ++Tick)
    {
        Physics::Tick(At30, 2.0f * Dt);
        Physics::Tick(At60, Dt);
        Physics::Tick(At60, Dt);
    }
    const float Y30 = At30.Get<Transform>(Falling30).Position.y;
    const float Y60 = At60.Get<Transform>(Falling60).Position.y;
    INFO("y at 30 Hz " << Y30 << ", at 60 Hz " << Y60);
    REQUIRE(Y60 < 6.0f);
    REQUIRE(Y30 == Catch::Approx(Y60).margin(1e-4));
}

TEST_CASE("Provider: a restored state gives the same future", "[physics][provider][determinism]")
{
    const std::shared_ptr<PhysicsProvider> Provider = GetProviderOrSkip();
    if (!HasCapability(Provider->GetCapabilities(), PhysicsCapability::SaveRestore))
    {
        SKIP("The provider cannot save and restore a scene");
    }

    Fling::EntityStorage Reg;
    Physics::InitWorld(Reg, Provider);
    BuildPyramidScene(Reg);

    // Run until the ball is about to hit the pyramid, then save
    TickFor(Reg, 100);
    PhysicsSnapshot Saved;
    REQUIRE(Physics::SaveState(Reg, Saved));
    REQUIRE_FALSE(Saved.m_SceneState.empty());

    // The first future
    std::vector<uint64> First;
    for (int i = 0; i < 120; ++i)
    {
        Physics::Tick(Reg, Dt);
        First.push_back(HashBodies(Reg));
    }

    // Restore and run the same ticks again
    REQUIRE(Physics::RestoreState(Reg, Saved));
    for (int i = 0; i < 120; ++i)
    {
        Physics::Tick(Reg, Dt);
        REQUIRE(HashBodies(Reg) == First[static_cast<size_t>(i)]);
    }
}

TEST_CASE("Provider: a restored state keeps the requests that waited at the save", "[physics][provider][determinism]")
{
    const std::shared_ptr<PhysicsProvider> Provider = GetProviderOrSkip();
    if (!HasCapability(Provider->GetCapabilities(), PhysicsCapability::SaveRestore))
    {
        SKIP("The provider cannot save and restore a scene");
    }

    Fling::EntityStorage Reg;
    Physics::InitWorld(Reg, Provider);
    const Fling::Entity Ball = AddBody(Reg, ColliderShape::Sphere, glm::vec3(0.0f, 5.0f, 0.0f), 1.0f);
    TickFor(Reg, 1);

    // Requested before the save, applied by the tick after it
    Physics::ApplyImpulse(Reg, Ball, glm::vec3(4.0f, 0.0f, 0.0f));
    PhysicsSnapshot Saved;
    REQUIRE(Physics::SaveState(Reg, Saved));
    TickFor(Reg, 1);
    const uint64 First = HashBodies(Reg);

    // A request made after the save is not part of the restored state
    Physics::ApplyImpulse(Reg, Ball, glm::vec3(0.0f, 0.0f, 9.0f));
    REQUIRE(Physics::RestoreState(Reg, Saved));
    TickFor(Reg, 1);
    REQUIRE(HashBodies(Reg) == First);
}

TEST_CASE("Provider: worker threads give the same bits as one thread", "[physics][provider][determinism][Threading]")
{
    const std::shared_ptr<PhysicsProvider> Provider = GetProviderOrSkip();
    if (!HasCapability(Provider->GetCapabilities(), PhysicsCapability::Multithreaded))
    {
        SKIP("The provider does not use worker threads");
    }

    Fling::EntityStorage OneThread;
    Fling::EntityStorage Workers;
    Physics::InitWorld(OneThread, Provider, WithWorkers(0));
    Physics::InitWorld(Workers, Provider, WithWorkers(3));
    BuildPyramidScene(OneThread);
    BuildPyramidScene(Workers);

    bool bSawContacts = false;
    for (int i = 0; i < 240; ++i)
    {
        Physics::Tick(OneThread, Dt);
        Physics::Tick(Workers, Dt);
        REQUIRE(HashBodies(OneThread) == HashBodies(Workers));

        // Jolt reports contacts from its job threads in any order. ContactEvents
        // must still have the same order.
        REQUIRE(ContactPairs(OneThread) == ContactPairs(Workers));
        bSawContacts = bSawContacts || !ContactPairs(Workers).empty();
    }
    REQUIRE(bSawContacts);
}

TEST_CASE("Provider: physics workers are engine threads", "[physics][provider][Threading]")
{
    const std::shared_ptr<PhysicsProvider> Provider = GetProviderOrSkip();
    if (!HasCapability(Provider->GetCapabilities(), PhysicsCapability::Multithreaded))
    {
        SKIP("The provider does not use worker threads");
    }

    auto CountWorkers = []()
    {
        int Count = 0;
        for (const ThreadInfo& Info : ThreadManager::GetThreads())
        {
            Count += (Info.Name.rfind("Physics Worker ", 0) == 0) ? 1 : 0;
        }
        return Count;
    };

    const int Before = CountWorkers();
    {
        Fling::EntityStorage Reg;
        Physics::InitWorld(Reg, Provider, WithWorkers(2));
        REQUIRE(CountWorkers() == Before + 2);

        BuildPyramidScene(Reg);
        TickFor(Reg, 30);

        // ShutdownWorld destroys the scene, which stops and joins its workers
        Physics::ShutdownWorld(Reg);
    }
    REQUIRE(CountWorkers() == Before);
}

TEST_CASE("Provider: the pyramid scene matches the saved result on every platform", "[physics][provider][determinism]")
{
    const std::shared_ptr<PhysicsProvider> Provider = GetProviderOrSkip();
    if (!HasCapability(Provider->GetCapabilities(), PhysicsCapability::CrossPlatformDeterministic))
    {
        SKIP("The provider does not claim cross-platform determinism");
    }

    // The same hash with no workers and with workers
    const uint32 WorkerCount = GENERATE(0u, 3u);
    Fling::EntityStorage Reg;
    Physics::InitWorld(Reg, Provider, WithWorkers(WorkerCount));
    BuildPyramidScene(Reg);
    TickFor(Reg, 240);

    // Every platform and compiler must give exactly this hash. If a change to
    // the provider or its settings changes the result on purpose, update the
    // value on every platform in the same change.
    const uint64 Hash = HashBodies(Reg);
    INFO("Provider " << Provider->GetName() << ", " << WorkerCount << " workers, hash 0x" << std::hex << Hash);
    REQUIRE(Hash == 0xfc93dbceefb1b6c1ull);
}

TEST_CASE("Provider: rotated bodies match the saved result on every platform", "[physics][provider][determinism]")
{
    // Rotations come from Euler degrees through SimMath and go to the provider as quaternions:
    // no platform sin, cos or atan2 on the path, so Windows and Linux give the same bits
    const std::shared_ptr<PhysicsProvider> Provider = GetProviderOrSkip();
    if (!HasCapability(Provider->GetCapabilities(), PhysicsCapability::CrossPlatformDeterministic))
    {
        SKIP("The provider does not claim cross-platform determinism");
    }
    const uint32 WorkerCount = GENERATE(0u, 3u);
    Fling::EntityStorage Reg;
    Physics::InitWorld(Reg, Provider, WithWorkers(WorkerCount));
    BuildTumblingScene(Reg);
    TickFor(Reg, 240);

    // Every platform and compiler must give exactly this hash (see the pyramid scene above)
    const uint64 Hash = HashBodies(Reg, true);
    INFO("Provider " << Provider->GetName() << ", " << WorkerCount << " workers, hash 0x" << std::hex << Hash);
    REQUIRE(Hash == 0xabc02bf04ce450ecull);
}

namespace
{
    /** A body that PushSystem pushes on +X each tick. */
    struct Pushed
    {
        static constexpr Fling::ComponentInfo Component{.Name = "PhysicsTest.Pushed"};
        float Impulse = 1.0f;
    };

    /** Asks for an impulse on each Pushed body, every tick, the way gameplay does. */
    class PushSystem final
        : public Fling::System<PushSystem, Fling::Access<Fling::Read<Pushed>, Fling::Append<Fling::PhysicsCommands>>>
    {
    public:
        static constexpr Fling::SystemInfo Info{.Name = "PhysicsTest.Push", .In = Fling::Order::Simulation};

        void FixedUpdate(Context& ctx) const
        {
            for (auto [entity, pushed] : ctx.Query<const Pushed>())
            {
                ctx.Queue<Fling::PhysicsCommands>().Push(Fling::PhysicsCommand{
                    entity, Fling::PhysicsCommandType::Impulse, glm::vec3(pushed.Impulse, 0.0f, 0.0f)});
            }
        }
    };
} // namespace

TEST_CASE("Physics.Step runs in the schedule, after the systems that append commands", "[physics][provider]")
{
    std::shared_ptr<PhysicsProvider> Provider = GetProviderOrSkip();

    Fling::EntityStorage Reg;
    Fling::SystemRegistry Systems;
    Fling::ModuleRegistration Modules(Systems);
    RegisterPhysics(Modules);
    Modules.Component<Pushed>();
    Modules.System<PushSystem>();

    Fling::ScheduleResult Schedule = Systems.BuildSchedule();
    REQUIRE(Schedule.ErrorReport() == "");
    Fling::SystemRunner Runner(Systems, std::move(Schedule.Value), Reg);
    Runner.Create();
    Physics::InitWorld(Reg, Provider);
    Reg.Singleton<PhysicsSettings>().m_Gravity = glm::vec3(0.0f);

    const Fling::Entity Box = AddBody(Reg, ColliderShape::Box, glm::vec3(0.0f), 1.0f);
    Reg.Add<Pushed>(Box);

    Runner.RunTick(Fling::WorldRole::Play);
    Runner.RunTick(Fling::WorldRole::Play);

    // One impulse of 1 per tick on a mass of 1
    REQUIRE(Reg.Has<PhysicsBody>(Box));
    REQUIRE(Reg.Get<RigidBody>(Box).m_Velocity.x == Catch::Approx(2.0f).epsilon(1e-3));
    REQUIRE(Reg.Singleton<PhysicsCommands>().Requests.empty());

    Physics::ShutdownWorld(Reg);
    Runner.Destroy();
}

namespace
{
    /** Physics as the engine sets it up: one scene for the life of the world, not one a session. */
    class PhysicsGame final : public Fling::Game
    {
    public:
        explicit PhysicsGame(std::shared_ptr<PhysicsProvider> t_Provider) : m_Provider(std::move(t_Provider)) {}

        void Init(Fling::EntityStorage& t_Reg) override { Physics::InitWorld(t_Reg, m_Provider); }
        void Register(Fling::ModuleRegistration& t_Modules) override
        {
            Fling::RegisterEngine(t_Modules);
            RegisterPhysics(t_Modules);
        }
        void OnStartGame(Fling::EntityStorage&) override {}
        void OnStopGame(Fling::EntityStorage&) override {}
        void Shutdown(Fling::EntityStorage& t_Reg) override { Physics::ShutdownWorld(t_Reg); }

    private:
        std::shared_ptr<PhysicsProvider> m_Provider;
    };
} // namespace

TEST_CASE("Provider: a second play session gives the same bits, also after the level loads again",
          "[physics][provider][determinism]")
{
    // The bodies are made in entity order, and contacts depend on it. Mutation note: fails if
    // World::StopGame gives the entities other handles, EntityStorage::Clear keeps the free list
    // in the order that the entities were destroyed, or Physics.Step keeps the scene.
    Fling::World World(std::make_shared<PhysicsGame>(GetProviderOrSkip()));
    Fling::SystemRunnerConfig Config;
    Config.OneTickPerFrame = true;
    World.SetSystemRunnerConfig(Config);
    REQUIRE(World.Init());

    // The level as a file has it. The names make the file's order
    BuildTumblingScene(World.GetStorage());
    Fling::Json Level;
    REQUIRE(World.SaveToJson(Level, "Tumbling"));

    const auto Play = [&World]()
    {
        World.RequestGameStart();
        for (int i = 0; i < 120; ++i)
        {
            World.Update(Dt);
        }
        REQUIRE(World.IsPlaying());
        const uint64 Hash = HashBodies(World.GetStorage(), true);
        World.RequestGameStop();
        World.Update(Dt);
        REQUIRE_FALSE(World.IsPlaying());
        return Hash;
    };

    REQUIRE(World.LoadFromJson(Level, "Tumbling"));
    const uint64 First = Play();
    CHECK(Play() == First);
    CHECK(Play() == First);
    REQUIRE(World.LoadFromJson(Level, "Tumbling"));
    CHECK(Play() == First);
    World.Shutdown();
}
