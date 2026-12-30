// Jolt.h must come before every other Jolt header, so the include sorter must not move it
// clang-format off
#include <Jolt/Jolt.h>
// clang-format on

#include "JoltJobSystem.h"
#include "Logger.h"
#include "MathUtils.h"
#include "PhysicsProvider.h"
#include "Strings/String.h"
#include "Threading/Mutex.h"
#include "Threading/ThreadSafety.h"

#include <algorithm>
#include <cassert>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseQuery.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/TransformedShape.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/StateRecorderImpl.h>
#include <Jolt/RegisterTypes.h>
#include <limits>
#include <memory>
#include <vector>

namespace Fling
{
    namespace
    {
        JPH::Vec3 ToJolt(const glm::vec3& t_Vec)
        {
            return JPH::Vec3(t_Vec.x, t_Vec.y, t_Vec.z);
        }

        glm::vec3 ToGlm(JPH::Vec3Arg t_Vec)
        {
            return glm::vec3(t_Vec.GetX(), t_Vec.GetY(), t_Vec.GetZ());
        }

        JPH::Quat ToJolt(const glm::quat& t_Rot)
        {
            return JPH::Quat(t_Rot.x, t_Rot.y, t_Rot.z, t_Rot.w).Normalized();
        }

        glm::quat ToGlm(JPH::QuatArg t_Rot)
        {
            return glm::quat(t_Rot.GetW(), t_Rot.GetX(), t_Rot.GetY(), t_Rot.GetZ());
        }

        void JoltTrace(const char* t_Format, ...)
        {
            char Buffer[1024];
            va_list Args;
            va_start(Args, t_Format);
            std::vsnprintf(Buffer, sizeof(Buffer), t_Format, Args);
            va_end(Args);
            F_LOG_TRACE("Jolt: {}", Buffer);
        }

#ifdef JPH_ENABLE_ASSERTS
        bool JoltAssertFailed(const char* t_Expression, const char* t_Message, const char* t_File, JPH::uint t_Line)
        {
            F_LOG_ERROR("Jolt assert: {} ({}) at {}:{}", t_Expression, t_Message ? t_Message : "", t_File, t_Line);
            return true; // Break into the debugger
        }
#endif

        /**
         * Jolt's process-wide setup: the allocator, the type factory, and the type
         * registry. It must exist while any Jolt scene exists. The provider and
         * every scene hold a reference, and the last one to go shuts Jolt down.
         */
        class JoltRuntime
        {
        public:
            JoltRuntime()
            {
                JPH::RegisterDefaultAllocator();
                JPH::Trace = JoltTrace;
                JPH_IF_ENABLE_ASSERTS(JPH::AssertFailed = JoltAssertFailed;)
                JPH::Factory::sInstance = new JPH::Factory();
                JPH::RegisterTypes();
            }

            ~JoltRuntime()
            {
                JPH::UnregisterTypes();
                delete JPH::Factory::sInstance;
                JPH::Factory::sInstance = nullptr;
            }

            JoltRuntime(const JoltRuntime&) = delete;
            JoltRuntime& operator=(const JoltRuntime&) = delete;

            /** The runtime, created if no one holds it. */
            static std::shared_ptr<JoltRuntime> Acquire()
            {
                ScopedLock Lock(s_Mutex);
                std::shared_ptr<JoltRuntime> Runtime = s_Current.lock();
                if (!Runtime)
                {
                    Runtime = std::make_shared<JoltRuntime>();
                    s_Current = Runtime;
                }
                return Runtime;
            }

        private:
            // Jolt's setup is process-wide, so the one runtime is shared by every provider
            static inline Mutex s_Mutex;
            static inline std::weak_ptr<JoltRuntime> s_Current FLING_GUARDED_BY(s_Mutex);
        };

        // Two object layers: bodies that never move do not collide with each other
        namespace Layers
        {
            constexpr JPH::ObjectLayer NonMoving = 0;
            constexpr JPH::ObjectLayer Moving = 1;
        } // namespace Layers

        namespace BroadPhaseLayers
        {
            constexpr JPH::BroadPhaseLayer NonMoving(0);
            constexpr JPH::BroadPhaseLayer Moving(1);
            constexpr JPH::uint Count = 2;
        } // namespace BroadPhaseLayers

        class BroadPhaseLayerMap final : public JPH::BroadPhaseLayerInterface
        {
        public:
            JPH::uint GetNumBroadPhaseLayers() const override { return BroadPhaseLayers::Count; }

            JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer t_Layer) const override
            {
                return t_Layer == Layers::NonMoving ? BroadPhaseLayers::NonMoving : BroadPhaseLayers::Moving;
            }

#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
            const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer t_Layer) const override
            {
                return t_Layer == BroadPhaseLayers::NonMoving ? "NonMoving" : "Moving";
            }
#endif
        };

        class ObjectVsBroadPhaseFilter final : public JPH::ObjectVsBroadPhaseLayerFilter
        {
        public:
            bool ShouldCollide(JPH::ObjectLayer t_Layer, JPH::BroadPhaseLayer t_BroadPhase) const override
            {
                return t_Layer == Layers::Moving || t_BroadPhase == BroadPhaseLayers::Moving;
            }
        };

        class ObjectPairFilter final : public JPH::ObjectLayerPairFilter
        {
        public:
            bool ShouldCollide(JPH::ObjectLayer t_A, JPH::ObjectLayer t_B) const override
            {
                return t_A == Layers::Moving || t_B == Layers::Moving;
            }
        };

        /** Collects the contacts of one step. Jolt can call it from job threads, so it locks. */
        class ContactCollector final : public JPH::ContactListener
        {
        public:
            void OnContactAdded(const JPH::Body& t_A,
                                const JPH::Body& t_B,
                                const JPH::ContactManifold& t_Manifold,
                                JPH::ContactSettings& t_Settings) override
            {
                (void)t_Settings;
                Record(t_A, t_B, t_Manifold);
            }

            void OnContactPersisted(const JPH::Body& t_A,
                                    const JPH::Body& t_B,
                                    const JPH::ContactManifold& t_Manifold,
                                    JPH::ContactSettings& t_Settings) override
            {
                (void)t_Settings;
                Record(t_A, t_B, t_Manifold);
            }

            /** The length of one collision step of the next Update. */
            void SetCollisionStepTime(float t_Seconds) { m_CollisionStepTime = t_Seconds; }

            void Clear()
            {
                ScopedLock Lock(m_Mutex);
                m_Contacts.clear();
            }

            void CopyTo(std::vector<PhysicsContact>& t_Out) const
            {
                ScopedLock Lock(m_Mutex);
                t_Out.insert(t_Out.end(), m_Contacts.begin(), m_Contacts.end());
            }

        private:
            void Record(const JPH::Body& t_A, const JPH::Body& t_B, const JPH::ContactManifold& t_Manifold)
            {
                const uint32 Count = static_cast<uint32>(t_Manifold.mRelativeContactPointsOn1.size());
                for (uint32 i = 0; i < Count; ++i)
                {
                    if (!SolverPushes(t_A, t_B, t_Manifold, i))
                    {
                        continue;
                    }

                    PhysicsContact Contact;
                    Contact.m_UserDataA = t_A.GetUserData();
                    Contact.m_UserDataB = t_B.GetUserData();
                    const JPH::RVec3 Point = t_Manifold.GetWorldSpaceContactPointOn1(i);
                    Contact.m_Point = glm::vec3(float(Point.GetX()), float(Point.GetY()), float(Point.GetZ()));

                    ScopedLock Lock(m_Mutex);
                    m_Contacts.push_back(Contact);
                    return;
                }
            }

            /**
             * True if the bodies touch at this point, or are so near that the solver must push them
             * in this collision step. A negative depth is a gap (a speculative contact): the solver
             * pushes only if the bodies approach each other fast enough to close the gap in the step.
             * This is the test that Jolt uses to give restitution. The solver has not run yet, so a
             * push that only another contact of the same step causes is not known here.
             */
            bool SolverPushes(const JPH::Body& t_A,
                              const JPH::Body& t_B,
                              const JPH::ContactManifold& t_Manifold,
                              uint32 t_Point) const
            {
                if (t_Manifold.mPenetrationDepth >= 0.0f)
                {
                    return true;
                }

                const JPH::RVec3 OnA = t_Manifold.GetWorldSpaceContactPointOn1(t_Point);
                const JPH::RVec3 OnB = t_Manifold.GetWorldSpaceContactPointOn2(t_Point);
                const JPH::Vec3 Normal = t_Manifold.mWorldSpaceNormal; // From A to B
                const JPH::RVec3 Middle = OnA + 0.5f * JPH::Vec3(OnB - OnA);
                const float Depth = JPH::Vec3(OnA - OnB).Dot(Normal);
                const float NormalVelocity = (t_B.GetPointVelocity(Middle) - t_A.GetPointVelocity(Middle)).Dot(Normal);
                return NormalVelocity * m_CollisionStepTime < Depth;
            }

            // Set between steps, and only read by the job threads
            float m_CollisionStepTime = 0.0f;

            // Jolt calls the listener from its job threads, in no fixed order. The
            // Physics module sorts the contacts, so the order does not matter here.
            mutable Mutex m_Mutex;
            std::vector<PhysicsContact> m_Contacts FLING_GUARDED_BY(m_Mutex);
        };

        /** A Jolt PhysicsSystem. A body ID is Jolt's BodyID (index and sequence number). */
        class JoltPhysicsScene final : public PhysicsScene
        {
        public:
            JoltPhysicsScene(std::shared_ptr<JoltRuntime> t_Runtime, const PhysicsSceneDesc& t_Desc)
                : m_Runtime(std::move(t_Runtime))
            {
                constexpr JPH::uint MaxBodies = 65536;
                constexpr JPH::uint NumBodyMutexes = 0; // 0 = Jolt picks
                constexpr JPH::uint MaxBodyPairs = 65536;
                const uint32 MaxContactConstraints = Math::Clamp<uint32>(
                    t_Desc.m_MaxContactConstraints, 1, JPH::PhysicsSystem::cMaxContactConstraintsLimit);
                if (MaxContactConstraints != t_Desc.m_MaxContactConstraints)
                {
                    F_LOG_WARN("Jolt cannot have a limit of {} contact constraints. Using {}",
                               t_Desc.m_MaxContactConstraints,
                               MaxContactConstraints);
                }

                // Each step takes the memory for every contact constraint of the limit from here, so the size
                // follows the limit. The rest is for islands and body pairs. A step that needs more uses malloc
                constexpr uint64 BytesPerConstraint = JPH::ContactConstraintManager::cMaxConstraintSize + 64;
                constexpr uint64 OtherBytes = 4 * 1024 * 1024;
                const uint64 TempBytes = Math::Min<uint64>(MaxContactConstraints * BytesPerConstraint + OtherBytes,
                                                           std::numeric_limits<uint32>::max());
                m_TempAllocator =
                    std::make_unique<JPH::TempAllocatorImplWithMallocFallback>(static_cast<uint32>(TempBytes));

                // Jolt gives the same result with any number of workers. With 0, the
                // game thread runs every job.
                m_JobSystem = std::make_unique<JoltJobSystem>(
                    JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, t_Desc.m_WorkerThreadCount);

                m_MaxContactConstraints = MaxContactConstraints;
                m_System = std::make_unique<JPH::PhysicsSystem>();
                m_System->Init(MaxBodies,
                               NumBodyMutexes,
                               MaxBodyPairs,
                               MaxContactConstraints,
                               m_BroadPhaseLayers,
                               m_ObjectVsBroadPhase,
                               m_ObjectPairs);
                m_System->SetContactListener(&m_Contacts);
                m_System->SetGravity(ToJolt(t_Desc.m_Gravity));
            }

            ~JoltPhysicsScene() override
            {
                JPH::BodyIDVector Bodies;
                m_System->GetBodies(Bodies);
                if (!Bodies.empty())
                {
                    JPH::BodyInterface& Interface = m_System->GetBodyInterfaceNoLock();
                    Interface.RemoveBodies(Bodies.data(), static_cast<int>(Bodies.size()));
                    Interface.DestroyBodies(Bodies.data(), static_cast<int>(Bodies.size()));
                }

                // The system uses the filters and the listener, so it goes first
                m_System.reset();
            }

            void CreateBodies(std::span<const PhysicsBodyDesc> t_Descs, std::span<PhysicsBodyId> t_OutIds) override
            {
                assert(t_Descs.size() == t_OutIds.size());
                JPH::BodyInterface& Interface = m_System->GetBodyInterface();

                for (size_t i = 0; i < t_Descs.size(); ++i)
                {
                    const PhysicsBodyDesc& Desc = t_Descs[i];
                    const bool bDynamic = Desc.m_MotionType == PhysicsMotionType::Dynamic && Desc.m_Mass > 0.0f;

                    JPH::RefConst<JPH::Shape> Shape;
                    if (Desc.m_Shape.m_Type == PhysicsShapeType::Sphere)
                    {
                        Shape = new JPH::SphereShape(std::max(Desc.m_Shape.m_Radius, 1e-3f));
                    }
                    else
                    {
                        const glm::vec3 Half = glm::max(Desc.m_Shape.m_HalfExtents, glm::vec3(1e-3f));
                        // The convex radius must not be larger than the smallest half extent
                        const float ConvexRadius =
                            std::min(JPH::cDefaultConvexRadius, 0.5f * glm::min(Half.x, glm::min(Half.y, Half.z)));
                        Shape = new JPH::BoxShape(ToJolt(Half), ConvexRadius);
                    }

                    JPH::BodyCreationSettings Settings(
                        Shape,
                        JPH::RVec3(Desc.m_Position.x, Desc.m_Position.y, Desc.m_Position.z),
                        ToJolt(Desc.m_Rotation),
                        bDynamic ? JPH::EMotionType::Dynamic : JPH::EMotionType::Static,
                        bDynamic ? Layers::Moving : Layers::NonMoving);
                    Settings.mFriction = Desc.m_Friction;
                    Settings.mRestitution = Desc.m_Restitution;
                    Settings.mLinearDamping = Desc.m_LinearDamping;
                    Settings.mAngularDamping = Desc.m_AngularDamping;
                    Settings.mUserData = Desc.m_UserData;
                    if (bDynamic)
                    {
                        Settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
                        Settings.mMassPropertiesOverride.mMass = Desc.m_Mass;
                        Settings.mLinearVelocity = ToJolt(Desc.m_LinearVelocity);
                        Settings.mAngularVelocity = ToJolt(Desc.m_AngularVelocity);
                    }

                    const JPH::BodyID Id = Interface.CreateAndAddBody(
                        Settings, bDynamic ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);

                    if (Id.IsInvalid())
                    {
                        F_LOG_ERROR("Jolt could not create a body: the scene is full");
                        t_OutIds[i] = PhysicsBodyId{};
                    }
                    else
                    {
                        t_OutIds[i].m_Value = Id.GetIndexAndSequenceNumber();
                    }
                }
            }

            void DestroyBodies(std::span<const PhysicsBodyId> t_Ids) override
            {
                JPH::BodyInterface& Interface = m_System->GetBodyInterface();
                std::vector<JPH::AABox> Freed;
                for (const PhysicsBodyId& Id : t_Ids)
                {
                    if (!Id.IsValid())
                    {
                        continue;
                    }

                    const JPH::BodyID BodyId(static_cast<JPH::uint32>(Id.m_Value));
                    if (Interface.IsAdded(BodyId))
                    {
                        Freed.push_back(Interface.GetTransformedShape(BodyId).GetWorldSpaceBounds());
                        Interface.RemoveBody(BodyId);
                        Interface.DestroyBody(BodyId);
                    }
                }

                WakeBodiesAt(Freed);
            }

            void ApplyCommands(std::span<const PhysicsBodyCommand> t_Commands) override
            {
                JPH::BodyInterface& Interface = m_System->GetBodyInterface();
                for (const PhysicsBodyCommand& Command : t_Commands)
                {
                    if (!Command.m_Body.IsValid())
                    {
                        continue;
                    }

                    const JPH::BodyID BodyId(static_cast<JPH::uint32>(Command.m_Body.m_Value));
                    if (!Interface.IsAdded(BodyId) || Interface.GetMotionType(BodyId) != JPH::EMotionType::Dynamic)
                    {
                        continue;
                    }

                    const JPH::Vec3 Value = ToJolt(Command.m_Value);
                    switch (Command.m_Type)
                    {
                    case PhysicsBodyCommandType::Impulse:
                        Interface.AddImpulse(BodyId, Value);
                        break;
                    case PhysicsBodyCommandType::AngularImpulse:
                        Interface.AddAngularImpulse(BodyId, Value);
                        break;
                    case PhysicsBodyCommandType::SetLinearVelocity:
                        Interface.SetLinearVelocity(BodyId, Value);
                        Interface.ActivateBody(BodyId);
                        break;
                    }
                }
            }

            void SetGravity(const glm::vec3& t_Gravity) override
            {
                const JPH::Vec3 Gravity = ToJolt(t_Gravity);
                if (Gravity == m_System->GetGravity())
                {
                    return;
                }
                m_System->SetGravity(Gravity);

                // Jolt does not wake a sleeping body for a new gravity
                JPH::BodyIDVector Bodies;
                m_System->GetBodies(Bodies);
                if (!Bodies.empty())
                {
                    m_System->GetBodyInterface().ActivateBodies(Bodies.data(), static_cast<int>(Bodies.size()));
                }
            }

            void Step(float t_DeltaTime) override
            {
                m_Contacts.Clear();

                // Bodies awake before or after the step can have moved
                AddActiveBodies();

                // One Update makes the jobs of all its collision steps before it runs them, and keeps
                // them until it returns. With many steps and workers they do not fit in the job system,
                // and the Update never returns. So a long step is more than one Update.
                constexpr uint32 MaxCollisionStepsPerUpdate = 4;
                const uint32 TotalSteps = PhysicsCollisionSteps(t_DeltaTime);
                m_Contacts.SetCollisionStepTime(t_DeltaTime / static_cast<float>(TotalSteps));
                JPH::EPhysicsUpdateError Error = JPH::EPhysicsUpdateError::None;
                for (uint32 Done = 0; Done < TotalSteps;)
                {
                    const uint32 Steps = Math::Min(TotalSteps - Done, MaxCollisionStepsPerUpdate);
                    Error |=
                        m_System->Update(t_DeltaTime * (static_cast<float>(Steps) / static_cast<float>(TotalSteps)),
                                         static_cast<int>(Steps),
                                         m_TempAllocator.get(),
                                         m_JobSystem.get());
                    Done += Steps;
                    AddActiveBodies();
                }

                if (Error != JPH::EPhysicsUpdateError::None)
                {
                    F_LOG_WARN("Jolt ignored contacts in a step (error 0x{:x}), so the result can differ between runs. "
                               "Raise [Physics] MaxContactConstraints in the config file, now {}",
                               static_cast<uint32>(Error),
                               m_MaxContactConstraints);
                }
            }

            void ReadBodies(std::vector<PhysicsBodyState>& t_Out, bool t_IncludeSleeping) const override
            {
                JPH::BodyIDVector Bodies;
                if (t_IncludeSleeping)
                {
                    m_System->GetBodies(Bodies);
                }
                else
                {
                    Bodies.assign(m_MovedBodies.begin(), m_MovedBodies.end());
                }
                m_MovedBodies.clear();

                // The active list order changes as bodies sleep and wake. Sort it, so
                // the output order is the same on every run.
                std::sort(Bodies.begin(), Bodies.end());
                Bodies.erase(std::unique(Bodies.begin(), Bodies.end()), Bodies.end());

                const JPH::BodyInterface& Interface = m_System->GetBodyInterface();
                for (const JPH::BodyID& Id : Bodies)
                {
                    if (!Interface.IsAdded(Id) || Interface.GetMotionType(Id) != JPH::EMotionType::Dynamic)
                    {
                        continue;
                    }

                    JPH::RVec3 Position;
                    JPH::Quat Rotation;
                    Interface.GetPositionAndRotation(Id, Position, Rotation);

                    PhysicsBodyState State;
                    State.m_UserData = Interface.GetUserData(Id);
                    State.m_Position =
                        glm::vec3(float(Position.GetX()), float(Position.GetY()), float(Position.GetZ()));
                    State.m_Rotation = ToGlm(Rotation);
                    State.m_LinearVelocity = ToGlm(Interface.GetLinearVelocity(Id));
                    State.m_AngularVelocity = ToGlm(Interface.GetAngularVelocity(Id));
                    t_Out.push_back(State);
                }
            }

            void ReadContacts(std::vector<PhysicsContact>& t_Out) const override { m_Contacts.CopyTo(t_Out); }

            uint32 GetBodyCount() const override { return static_cast<uint32>(m_System->GetNumBodies()); }

            // A saved state is: the size of Jolt's data, the number of bodies, the body IDs, and
            // Jolt's data. Jolt cannot reject a bad state itself: it finds a missing body or the
            // end of the data only after it changed the scene, or it stops a debug build.

            bool SaveState(std::vector<uint8>& t_Out) const override
            {
                JPH::StateRecorderImpl Recorder;
                m_System->SaveState(Recorder);
                const String Data = Recorder.GetData();

                JPH::BodyIDVector Bodies;
                m_System->GetBodies(Bodies);

                const uint64 DataSize = Data.size();
                const uint32 BodyCount = static_cast<uint32>(Bodies.size());
                t_Out.clear();
                const auto Append = [&t_Out](const void* t_Bytes, size_t t_Size)
                {
                    const uint8* Begin = static_cast<const uint8*>(t_Bytes);
                    t_Out.insert(t_Out.end(), Begin, Begin + t_Size);
                };
                Append(&DataSize, sizeof(DataSize));
                Append(&BodyCount, sizeof(BodyCount));
                Append(Bodies.data(), Bodies.size() * sizeof(JPH::BodyID));
                Append(Data.data(), Data.size());
                return true;
            }

            bool RestoreState(std::span<const uint8> t_State) override
            {
                uint64 DataSize = 0;
                uint32 BodyCount = 0;
                constexpr size_t HeaderSize = sizeof(DataSize) + sizeof(BodyCount);
                if (t_State.size() < HeaderSize)
                {
                    return false;
                }
                std::memcpy(&DataSize, t_State.data(), sizeof(DataSize));
                std::memcpy(&BodyCount, t_State.data() + sizeof(DataSize), sizeof(BodyCount));

                const size_t IdBytes = size_t(BodyCount) * sizeof(JPH::BodyID);
                if (t_State.size() - HeaderSize < IdBytes || t_State.size() - HeaderSize - IdBytes != DataSize)
                {
                    return false;
                }

                const JPH::BodyInterface& Interface = m_System->GetBodyInterface();
                for (uint32 i = 0; i < BodyCount; ++i)
                {
                    JPH::BodyID Id;
                    std::memcpy(&Id, t_State.data() + HeaderSize + i * sizeof(Id), sizeof(Id));
                    if (!Interface.IsAdded(Id))
                    {
                        return false;
                    }
                }

                JPH::StateRecorderImpl Recorder;
                Recorder.WriteBytes(t_State.data() + HeaderSize + IdBytes, static_cast<size_t>(DataSize));
                Recorder.Rewind();
                return m_System->RestoreState(Recorder);
            }

        private:
            /**
             * Wake the sleeping bodies that touch the places of removed bodies. Jolt does not do
             * it, so a sleeping body would stay in the air when its support goes away.
             */
            void WakeBodiesAt(std::vector<JPH::AABox>& t_Places)
            {
                JPH::BodyInterface& Interface = m_System->GetBodyInterface();
                std::vector<JPH::BodyID> Sleeping;
                for (JPH::AABox& Place : t_Places)
                {
                    Place.ExpandBy(JPH::Vec3::sReplicate(m_System->GetPhysicsSettings().mSpeculativeContactDistance));

                    JPH::AllHitCollisionCollector<JPH::CollideShapeBodyCollector> Near;
                    m_System->GetBroadPhaseQuery().CollideAABox(Place, Near);
                    for (const JPH::BodyID& Id : Near.mHits)
                    {
                        // The bounds in the broad phase can be too large, by an amount that a saved
                        // state does not hold. Test the bounds of the body itself.
                        if (!Interface.IsActive(Id) && Interface.GetMotionType(Id) == JPH::EMotionType::Dynamic &&
                            Interface.GetTransformedShape(Id).GetWorldSpaceBounds().Overlaps(Place))
                        {
                            Sleeping.push_back(Id);
                        }
                    }
                }

                // The broad phase gives the bodies in the order of its tree. Wake them in one fixed order.
                std::sort(Sleeping.begin(), Sleeping.end());
                Sleeping.erase(std::unique(Sleeping.begin(), Sleeping.end()), Sleeping.end());
                if (!Sleeping.empty())
                {
                    Interface.ActivateBodies(Sleeping.data(), static_cast<int>(Sleeping.size()));
                }
            }

            void AddActiveBodies()
            {
                JPH::BodyIDVector Active;
                m_System->GetActiveBodies(JPH::EBodyType::RigidBody, Active);
                m_MovedBodies.insert(m_MovedBodies.end(), Active.begin(), Active.end());
            }

            /** Bodies that were awake during a step since the last ReadBodies. */
            mutable std::vector<JPH::BodyID> m_MovedBodies;

            // Jolt must stay set up until this scene is gone, so this is declared first
            std::shared_ptr<JoltRuntime> m_Runtime;

            BroadPhaseLayerMap m_BroadPhaseLayers;
            ObjectVsBroadPhaseFilter m_ObjectVsBroadPhase;
            ObjectPairFilter m_ObjectPairs;
            ContactCollector m_Contacts;

            uint32 m_MaxContactConstraints = 0;
            std::unique_ptr<JPH::TempAllocatorImplWithMallocFallback> m_TempAllocator;
            std::unique_ptr<JoltJobSystem> m_JobSystem;
            std::unique_ptr<JPH::PhysicsSystem> m_System;
        };

        class JoltPhysicsProvider final : public PhysicsProvider
        {
        public:
            JoltPhysicsProvider() : m_Runtime(JoltRuntime::Acquire()) {}

            StringView GetName() const override { return "Jolt"; }

            PhysicsCapability GetCapabilities() const override
            {
                PhysicsCapability Caps = PhysicsCapability::Deterministic | PhysicsCapability::SaveRestore |
                                         PhysicsCapability::Multithreaded;
#ifdef JPH_CROSS_PLATFORM_DETERMINISTIC
                Caps = Caps | PhysicsCapability::CrossPlatformDeterministic;
#endif
                return Caps;
            }

            std::unique_ptr<PhysicsScene> CreateScene(const PhysicsSceneDesc& t_Desc) override
            {
                return std::make_unique<JoltPhysicsScene>(m_Runtime, t_Desc);
            }

        private:
            std::shared_ptr<JoltRuntime> m_Runtime;
        };
    } // namespace
} // namespace Fling

// Jolt is built to give the same result on every platform, and a scene can be
// saved and restored (for rollback). Jolt has no rolling friction, so
// PhysicsBodyDesc::m_RollingFriction is ignored.
FLING_IMPLEMENT_PHYSICS_PROVIDER(Jolt, Fling::JoltPhysicsProvider)
