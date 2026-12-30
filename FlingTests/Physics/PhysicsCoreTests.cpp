#include "Components/Transform.h"
#include "Ecs/ModuleRegistration.h"
#include "Ecs/TypeRegistry.h"
#include "Physics.h"
#include "PhysicsComponents.h"
#include "PhysicsProvider.h"
#include "SimRate.h"
#include "Strings/String.h"

#include <catch2/catch_all.hpp>
#include <type_traits>

using Fling::String;
using Fling::StringView;

// Tests of the Physics module itself (the clock, the request queue, and the
// entity <-> body bookkeeping). They use the null provider, so they do not
// depend on a physics library. PhysicsProviderTests.cpp tests the simulation.

namespace
{
    using namespace Fling;

    constexpr float Dt = 1.0f / 60.0f;

    Fling::Entity AddBody(Fling::EntityStorage& t_Reg, ColliderShape t_Shape, const glm::vec3& t_Pos, float t_Mass)
    {
        const Fling::Entity Entity = t_Reg.Create();
        t_Reg.Add<Transform>(Entity).Position = t_Pos;
        t_Reg.Add<RigidBody>(Entity).m_Mass = t_Mass;
        t_Reg.Add<Collider>(Entity).m_Shape = t_Shape;
        return Entity;
    }

    /** A provider that records what the Physics module asks of it. */
    struct RecordingLog
    {
        std::vector<PhysicsBodyDesc> m_Created;
        std::vector<PhysicsBodyId> m_Destroyed;
        std::vector<PhysicsBodyCommand> m_Commands;
        std::vector<float> m_Steps;

        /** The contacts that each step reports, in this order. */
        std::vector<PhysicsContact> m_ContactsToReport;
    };

    class RecordingScene final : public PhysicsScene
    {
    public:
        explicit RecordingScene(std::shared_ptr<RecordingLog> t_Log) : m_Log(std::move(t_Log)) {}

        void CreateBodies(std::span<const PhysicsBodyDesc> t_Descs, std::span<PhysicsBodyId> t_OutIds) override
        {
            for (size_t i = 0; i < t_Descs.size(); ++i)
            {
                m_Log->m_Created.push_back(t_Descs[i]);
                t_OutIds[i].m_Value = m_NextId++;
                ++m_Count;
            }
        }

        void DestroyBodies(std::span<const PhysicsBodyId> t_Ids) override
        {
            for (const PhysicsBodyId& Id : t_Ids)
            {
                m_Log->m_Destroyed.push_back(Id);
                --m_Count;
            }
        }

        void ApplyCommands(std::span<const PhysicsBodyCommand> t_Commands) override
        {
            m_Log->m_Commands.insert(m_Log->m_Commands.end(), t_Commands.begin(), t_Commands.end());
        }

        void SetGravity(const glm::vec3& t_Gravity) override { (void)t_Gravity; }

        void Step(float t_DeltaTime) override { m_Log->m_Steps.push_back(t_DeltaTime); }

        void ReadBodies(std::vector<PhysicsBodyState>& t_Out, bool t_IncludeSleeping) const override
        {
            (void)t_Out;
            (void)t_IncludeSleeping;
        }

        void ReadContacts(std::vector<PhysicsContact>& t_Out) const override
        {
            t_Out.insert(t_Out.end(), m_Log->m_ContactsToReport.begin(), m_Log->m_ContactsToReport.end());
        }

        uint32 GetBodyCount() const override { return m_Count; }

    private:
        std::shared_ptr<RecordingLog> m_Log;
        uint64 m_NextId = 100;
        uint32 m_Count = 0;
    };

    class RecordingProvider final : public PhysicsProvider
    {
    public:
        explicit RecordingProvider(std::shared_ptr<RecordingLog> t_Log) : m_Log(std::move(t_Log)) {}

        StringView GetName() const override { return "Recording"; }

        PhysicsCapability GetCapabilities() const override { return PhysicsCapability::None; }

        std::unique_ptr<PhysicsScene> CreateScene(const PhysicsSceneDesc& t_Desc) override
        {
            (void)t_Desc;
            return std::make_unique<RecordingScene>(m_Log);
        }

    private:
        std::shared_ptr<RecordingLog> m_Log;
    };
} // namespace

TEST_CASE("Physics Tick without InitWorld does nothing", "[physics]")
{
    Fling::EntityStorage Reg;
    const Fling::Entity Ball = AddBody(Reg, ColliderShape::Sphere, glm::vec3(0.0f, 5.0f, 0.0f), 1.0f);

    Physics::Tick(Reg, Dt);

    REQUIRE_FALSE(Reg.Has<PhysicsBody>(Ball));
    REQUIRE(Physics::GetBodyCount(Reg) == 0);
    REQUIRE(Physics::GetProvider(Reg) == nullptr);
}

TEST_CASE("Physics InitWorld with no provider uses the null provider", "[physics]")
{
    Fling::EntityStorage Reg;
    Physics::InitWorld(Reg, nullptr);
    REQUIRE(Physics::GetProvider(Reg)->GetName() == "None");

    const Fling::Entity Ball = AddBody(Reg, ColliderShape::Sphere, glm::vec3(0.0f, 5.0f, 0.0f), 1.0f);
    Physics::Tick(Reg, Dt);

    // The body exists, but the null provider never moves it
    REQUIRE(Reg.Has<PhysicsBody>(Ball));
    REQUIRE(Physics::GetBodyCount(Reg) == 1);
    REQUIRE(Reg.Get<Transform>(Ball).Position.y == Catch::Approx(5.0f));

    Physics::ShutdownWorld(Reg);
    REQUIRE_FALSE(Reg.Has<PhysicsBody>(Ball));
    REQUIRE(Physics::GetProvider(Reg) == nullptr);
}

TEST_CASE("Physics gives the provider a body desc from the components", "[physics]")
{
    auto Log = std::make_shared<RecordingLog>();
    Fling::EntityStorage Reg;
    Physics::InitWorld(Reg, std::make_shared<RecordingProvider>(Log));

    const Fling::Entity Floor = AddBody(Reg, ColliderShape::Box, glm::vec3(0.0f, -1.0f, 0.0f), 0.0f);
    Reg.Get<Transform>(Floor).Scale = glm::vec3(40.0f, 0.1f, 40.0f);

    const Fling::Entity Ball = AddBody(Reg, ColliderShape::Sphere, glm::vec3(1.0f, 2.0f, 3.0f), 5.0f);
    Reg.Get<Transform>(Ball).Scale = glm::vec3(2.0f, 1.0f, 1.0f);
    Reg.Get<RigidBody>(Ball).m_Velocity = glm::vec3(6.0f, 0.0f, 0.0f);

    Physics::Tick(Reg, Dt);

    // The registry decides the order of the bodies, so find each one by its position
    REQUIRE(Log->m_Created.size() == 2);
    const bool bFloorFirst = Log->m_Created[0].m_Position.y < 0.0f;
    const PhysicsBodyDesc& FloorDesc = Log->m_Created[bFloorFirst ? 0 : 1];
    REQUIRE(FloorDesc.m_MotionType == PhysicsMotionType::Static);
    REQUIRE(FloorDesc.m_Shape.m_Type == PhysicsShapeType::Box);
    REQUIRE(FloorDesc.m_Shape.m_HalfExtents.x == Catch::Approx(20.0f));
    REQUIRE(FloorDesc.m_Shape.m_HalfExtents.y == Catch::Approx(0.05f));

    const PhysicsBodyDesc& BallDesc = Log->m_Created[bFloorFirst ? 1 : 0];
    REQUIRE(BallDesc.m_MotionType == PhysicsMotionType::Dynamic);
    REQUIRE(BallDesc.m_Shape.m_Type == PhysicsShapeType::Sphere);
    REQUIRE(BallDesc.m_Shape.m_Radius == Catch::Approx(1.0f)); // 0.5 * the largest scale axis
    REQUIRE(BallDesc.m_Mass == Catch::Approx(5.0f));
    REQUIRE(BallDesc.m_Position.z == Catch::Approx(3.0f));
    REQUIRE(BallDesc.m_LinearVelocity.x == Catch::Approx(6.0f));

    // A body is created one time only
    Physics::Tick(Reg, Dt);
    REQUIRE(Log->m_Created.size() == 2);
}

TEST_CASE("Physics runs one step of the tick's fixed delta", "[physics]")
{
    // The simulation rate is a setting, so the rule must hold at any rate
    for (const uint32 Hz : {30u, 60u, 144u})
    {
        CAPTURE(Hz);
        const float TickDelta = 1.0f / static_cast<float>(Hz);
        auto Log = std::make_shared<RecordingLog>();
        Fling::EntityStorage Reg;
        Physics::InitWorld(Reg, std::make_shared<RecordingProvider>(Log));

        // Each tick runs exactly one step, of exactly the tick's delta: physics has no clock of its own
        for (int Tick = 1; Tick <= 5; ++Tick)
        {
            Physics::Tick(Reg, TickDelta);
            REQUIRE(Log->m_Steps.size() == static_cast<size_t>(Tick));
            REQUIRE(Log->m_Steps.back() == TickDelta);
        }

        // A delta of 0 (no time) runs no step
        Physics::Tick(Reg, 0.0f);
        REQUIRE(Log->m_Steps.size() == 5);
        REQUIRE(Reg.Singleton<PhysicsWorld>().m_StepCount == 5);
    }
}

TEST_CASE("Physics splits a long step into collision steps of at most 1/60 s", "[physics]")
{
    struct Rate
    {
        uint32 Hz;
        uint32 Steps;
    };
    // The tick length as the runner gives it (SimTime::DeltaSeconds of SimRate::StepNs)
    for (const Rate Each : {Rate{1, 60}, Rate{20, 3}, Rate{30, 2}, Rate{60, 1}, Rate{144, 1}, Rate{1000, 1}})
    {
        CAPTURE(Each.Hz);
        const float Delta = static_cast<float>(static_cast<double>(SimRate::StepNs(Each.Hz)) * 1e-9);
        REQUIRE(PhysicsCollisionSteps(Delta) == Each.Steps);
    }
    REQUIRE(PhysicsCollisionSteps(1.0f / 60.0f) == 1);
    REQUIRE(PhysicsCollisionSteps(1.0f / 59.0f) == 2);
    REQUIRE(PhysicsCollisionSteps(0.0f) == 1);
}

TEST_CASE("Physics changes forces to impulses of force * tick time", "[physics]")
{
    for (const uint32 Hz : {30u, 60u})
    {
        CAPTURE(Hz);
        const float TickDelta = 1.0f / static_cast<float>(Hz);
        auto Log = std::make_shared<RecordingLog>();
        Fling::EntityStorage Reg;
        Physics::InitWorld(Reg, std::make_shared<RecordingProvider>(Log));

        const Fling::Entity Box = AddBody(Reg, ColliderShape::Box, glm::vec3(0.0f), 1.0f);
        Physics::Tick(Reg, TickDelta);
        const PhysicsBodyId Id = Reg.Get<PhysicsBody>(Box).m_Id;

        // Requests made before a tick are applied at its step
        Physics::ApplyForce(Reg, Box, glm::vec3(60.0f, 0.0f, 0.0f));
        Physics::ApplyImpulse(Reg, Box, glm::vec3(0.0f, 2.0f, 0.0f));
        Physics::ApplyTorque(Reg, Box, glm::vec3(0.0f, 0.0f, 8.0f));
        Physics::SetLinearVelocity(Reg, Box, glm::vec3(1.0f, 1.0f, 1.0f));
        Physics::Tick(Reg, TickDelta);
        REQUIRE(Reg.Singleton<PhysicsCommands>().Requests.empty());

        REQUIRE(Log->m_Commands.size() == 4);
        REQUIRE(Log->m_Commands[0].m_Body == Id);
        REQUIRE(Log->m_Commands[0].m_Type == PhysicsBodyCommandType::Impulse);
        REQUIRE(Log->m_Commands[0].m_Value.x == Catch::Approx(60.0f * TickDelta));
        REQUIRE(Log->m_Commands[1].m_Type == PhysicsBodyCommandType::Impulse);
        REQUIRE(Log->m_Commands[1].m_Value.y == Catch::Approx(2.0f));
        REQUIRE(Log->m_Commands[2].m_Type == PhysicsBodyCommandType::AngularImpulse);
        REQUIRE(Log->m_Commands[2].m_Value.z == Catch::Approx(8.0f * TickDelta));
        REQUIRE(Log->m_Commands[3].m_Type == PhysicsBodyCommandType::SetLinearVelocity);

        // A tick with no time runs no step, so its requests wait for the next step
        Log->m_Commands.clear();
        Physics::ApplyImpulse(Reg, Box, glm::vec3(0.0f, 3.0f, 0.0f));
        Physics::Tick(Reg, 0.0f);
        REQUIRE(Log->m_Commands.empty());
        Physics::Tick(Reg, TickDelta);
        REQUIRE(Log->m_Commands.size() == 1);
        REQUIRE(Log->m_Commands[0].m_Value.y == Catch::Approx(3.0f));
    }
}

TEST_CASE("Physics sorts and merges contacts, whatever order the provider gives", "[physics]")
{
    auto Log = std::make_shared<RecordingLog>();
    Fling::EntityStorage Reg;
    Physics::InitWorld(Reg, std::make_shared<RecordingProvider>(Log));

    const Fling::Entity A = Reg.Create();
    const Fling::Entity B = Reg.Create();
    const Fling::Entity C = Reg.Create();
    auto Contact = [](Fling::Entity t_A, Fling::Entity t_B, float t_Impulse, float t_X)
    {
        PhysicsContact Out;
        Out.m_UserDataA = t_A.ToBits();
        Out.m_UserDataB = t_B.ToBits();
        Out.m_Impulse = t_Impulse;
        Out.m_Point = glm::vec3(t_X, 0.0f, 0.0f);
        return Out;
    };

    // The same pairs in two orders, as worker threads could report them. B-A is A-B.
    const std::vector<PhysicsContact> Order1 = {
        Contact(C, B, 1.0f, 5.0f), Contact(A, B, 2.0f, 1.0f), Contact(B, A, 3.0f, 2.0f), Contact(A, C, 0.0f, 9.0f)};
    const std::vector<PhysicsContact> Order2 = {
        Contact(A, C, 0.0f, 9.0f), Contact(B, A, 3.0f, 2.0f), Contact(C, B, 1.0f, 5.0f), Contact(A, B, 2.0f, 1.0f)};

    std::vector<std::vector<ContactEvent>> Results;
    for (const std::vector<PhysicsContact>* Order : {&Order1, &Order2})
    {
        Log->m_ContactsToReport = *Order;
        Physics::Tick(Reg, Dt);
        Results.push_back(Reg.Singleton<ContactEvents>().m_Contacts);
    }

    for (const std::vector<ContactEvent>& Events : Results)
    {
        // One event for each pair, in pair order, with the largest impulse
        REQUIRE(Events.size() == 3);
        REQUIRE(Events[0].m_A == A);
        REQUIRE(Events[0].m_B == B);
        REQUIRE(Events[0].m_Impulse == 3.0f);
        REQUIRE(Events[0].m_Point.x == 2.0f);
        REQUIRE(Events[1].m_A == A);
        REQUIRE(Events[1].m_B == C);
        REQUIRE(Events[2].m_A == B);
        REQUIRE(Events[2].m_B == C);
    }
}

TEST_CASE("Physics orders contacts by entity index, whatever the generations are", "[physics]")
{
    auto Log = std::make_shared<RecordingLog>();
    Fling::EntityStorage Reg;
    Physics::InitWorld(Reg, std::make_shared<RecordingProvider>(Log));

    // Index 0 gets a second generation, as a slot does after its first entity is destroyed
    Reg.Destroy(Reg.Create());
    const Fling::Entity A = Reg.Create();
    const Fling::Entity B = Reg.Create();
    const Fling::Entity C = Reg.Create();
    REQUIRE(A < B);
    REQUIRE(A.ToBits() > B.ToBits());

    PhysicsContact BC;
    BC.m_UserDataA = B.ToBits();
    BC.m_UserDataB = C.ToBits();
    PhysicsContact BA;
    BA.m_UserDataA = B.ToBits();
    BA.m_UserDataB = A.ToBits();
    Log->m_ContactsToReport = {BC, BA};
    Physics::Tick(Reg, Dt);

    const std::vector<ContactEvent>& Events = Reg.Singleton<ContactEvents>().m_Contacts;
    REQUIRE(Events.size() == 2);
    REQUIRE(Events[0].m_A == A);
    REQUIRE(Events[0].m_B == B);
    REQUIRE(Events[1].m_A == B);
    REQUIRE(Events[1].m_B == C);
}

TEST_CASE("Physics removes the body of a destroyed entity", "[physics]")
{
    auto Log = std::make_shared<RecordingLog>();
    Fling::EntityStorage Reg;
    Physics::InitWorld(Reg, std::make_shared<RecordingProvider>(Log));

    const Fling::Entity A = AddBody(Reg, ColliderShape::Box, glm::vec3(0.0f), 1.0f);
    const Fling::Entity B = AddBody(Reg, ColliderShape::Sphere, glm::vec3(3.0f, 0.0f, 0.0f), 1.0f);
    Physics::Tick(Reg, Dt);
    REQUIRE(Physics::GetBodyCount(Reg) == 2);
    const PhysicsBodyId IdA = Reg.Get<PhysicsBody>(A).m_Id;

    // A request for a destroyed entity is dropped
    Physics::ApplyImpulse(Reg, A, glm::vec3(1.0f));
    Reg.Destroy(A);
    Physics::Tick(Reg, Dt);
    REQUIRE(Physics::GetBodyCount(Reg) == 1);
    REQUIRE(Log->m_Destroyed.size() == 1);
    REQUIRE(Log->m_Destroyed[0] == IdA);
    REQUIRE(Log->m_Commands.empty());

    // Losing the Collider also removes the body
    Reg.Remove<Collider>(B);
    Physics::Tick(Reg, Dt);
    REQUIRE(Physics::GetBodyCount(Reg) == 0);
    REQUIRE_FALSE(Reg.Has<PhysicsBody>(B));

    // reset() (a level load) removes every body
    AddBody(Reg, ColliderShape::Box, glm::vec3(0.0f), 1.0f);
    Physics::Tick(Reg, Dt);
    REQUIRE(Physics::GetBodyCount(Reg) == 1);
    Reg.Clear();
    Physics::Tick(Reg, Dt);
    REQUIRE(Physics::GetBodyCount(Reg) == 0);
}

TEST_CASE("Physics components round trip through JSON", "[physics]")
{
    RigidBody Body;
    Body.m_Mass = 5.0f;
    Body.m_Velocity = glm::vec3(6.0f, 0.0f, 1.0f);

    Collider Col;
    Col.m_Shape = ColliderShape::Sphere;
    Col.m_Radius = 0.75f;

    SystemRegistry Systems;
    ModuleRegistration Modules(Systems);
    RegisterPhysics(Modules);
    const TypeRegistry Types = TypeRegistry::Build(Modules);
    const TypeDesc* BodyType = Types.Find<RigidBody>();
    const TypeDesc* ColType = Types.Find<Collider>();
    REQUIRE(BodyType != nullptr);
    REQUIRE(ColType != nullptr);

    Json BodyJson = Json::Object();
    Json ColJson = Json::Object();
    SaveObject(*BodyType, &Body, BodyJson, {});
    SaveObject(*ColType, &Col, ColJson, {});

    // The shape saves by name, as levels have always written it
    REQUIRE(ColJson.GetString("shape") == "sphere");

    RigidBody LoadedBody;
    Collider LoadedCol;
    LoadObject(*BodyType, &LoadedBody, BodyJson, {});
    LoadObject(*ColType, &LoadedCol, ColJson, {});

    REQUIRE(LoadedBody.m_Mass == Catch::Approx(5.0f));
    REQUIRE(LoadedBody.m_Velocity.x == Catch::Approx(6.0f));
    REQUIRE(LoadedBody.m_Velocity.z == Catch::Approx(1.0f));
    REQUIRE(LoadedCol.m_Shape == ColliderShape::Sphere);
    REQUIRE(LoadedCol.m_Radius == Catch::Approx(0.75f));
}
