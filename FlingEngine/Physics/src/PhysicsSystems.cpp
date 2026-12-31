#include "Components/Transform.h"
#include "MathUtils.h"
#include "Physics.h"

#include <algorithm>
#include <cmath>
#include <glm/gtc/quaternion.hpp>
#include <type_traits>
#include <utility>
#include <vector>

// The physics phase. Each system is a free function with no state. Its comment
// lists the components that it reads and writes. Physics::Tick, at the end of
// this file, is the only caller and sets the order. State is in the singleton
// components of the registry (PhysicsWorld, PhysicsSettings, PhysicsCommands,
// ContactEvents), so two registries have two physics scenes. The systems use
// only the PhysicsScene interface, so they are the same for every provider.

namespace Fling
{
    namespace
    {
        uint64 ToUserData(Fling::Entity t_Entity)
        {
            return t_Entity.ToBits();
        }

        Fling::Entity FromUserData(uint64 t_UserData)
        {
            return Fling::Entity::FromBits(t_UserData);
        }

        // What a physics library can calculate with. A level is far inside of these, but an edit from outside
        // can have any number, and an assert of the library then ends the game
        constexpr float MaxCoordinate = 1.0e6f;
        constexpr float MaxExtent = 1.0e5f;
        constexpr float MinMass = 1.0e-3f;
        constexpr float MaxMass = 1.0e6f;
        constexpr float MaxSpeed = 500.0f;
        constexpr float MaxSpin = 45.0f;

        /** t_Value, made shorter if it is longer than t_Max. A vector that is not longer keeps its bits. */
        glm::vec3 LimitLength(const glm::vec3& t_Value, const float t_Max)
        {
            // First each axis, so that the square of a very large one is still a number
            const glm::vec3 Value = glm::clamp(t_Value, glm::vec3(-t_Max), glm::vec3(t_Max));
            const float Squared = glm::dot(Value, Value);
            // A little less than the limit, because the library rounds in another way
            return Squared > t_Max * t_Max ? Value * (0.999f * t_Max / std::sqrt(Squared)) : Value;
        }

        PhysicsShapeDesc MakeShapeDesc(const Collider& t_Collider, const glm::vec3& t_Scale)
        {
            const glm::vec3 Scale = glm::abs(t_Scale);

            PhysicsShapeDesc Shape;
            if (t_Collider.m_Shape == ColliderShape::Sphere)
            {
                Shape.m_Type = PhysicsShapeType::Sphere;
                Shape.m_Radius =
                    Math::Min(t_Collider.m_Radius * Math::Max(Scale.x, Math::Max(Scale.y, Scale.z)), MaxExtent);
            }
            else
            {
                Shape.m_Type = PhysicsShapeType::Box;
                Shape.m_HalfExtents = glm::min(t_Collider.m_HalfExtents * Scale, glm::vec3(MaxExtent));
            }
            return Shape;
        }

        /**
         * Create a body for each entity that has the components for one and has no body yet.
         * Reads: Transform, RigidBody, Collider. Writes: PhysicsBody (adds), PhysicsWorld.
         */
        void CreateBodiesSystem(Fling::EntityStorage& t_Reg, PhysicsWorld& t_World)
        {
            std::vector<Fling::Entity> Entities;
            std::vector<PhysicsBodyDesc> Descs;

            auto View = t_Reg.View<Transform, RigidBody, Collider>();

            // Only the entities with no body yet. In a steady tick there are none, so nothing is sorted.
            std::vector<Fling::Entity> Ordered;
            for (const Fling::Entity Entity : View)
            {
                if (!t_Reg.Has<PhysicsBody>(Entity))
                {
                    Ordered.push_back(Entity);
                }
            }
            if (Ordered.empty())
            {
                return;
            }

            // Physics libraries give different results for a different creation order,
            // so the order is a rule here, not whatever order the storage keeps:
            // highest entity index first (the newest entity of a fresh level first).
            std::sort(
                Ordered.begin(), Ordered.end(), [](const Fling::Entity a, const Fling::Entity b) { return b < a; });

            for (const Fling::Entity Entity : Ordered)
            {
                const Transform& Trans = View.Get<Transform>(Entity);
                const RigidBody& Body = View.Get<RigidBody>(Entity);

                PhysicsBodyDesc Desc;
                Desc.m_Shape = MakeShapeDesc(View.Get<Collider>(Entity), Trans.Scale);
                Desc.m_MotionType = (Body.m_Mass > 0.0f) ? PhysicsMotionType::Dynamic : PhysicsMotionType::Static;
                Desc.m_Position = glm::clamp(Trans.Position, glm::vec3(-MaxCoordinate), glm::vec3(MaxCoordinate));
                Desc.m_Rotation = Trans.Rotation;
                Desc.m_Mass = Body.m_Mass > 0.0f ? Math::Clamp(Body.m_Mass, MinMass, MaxMass) : Body.m_Mass;
                Desc.m_Friction = Body.m_Friction;
                Desc.m_RollingFriction = Body.m_RollingFriction;
                Desc.m_Restitution = Body.m_Restitution;
                Desc.m_LinearDamping = Body.m_LinearDamping;
                Desc.m_AngularDamping = Body.m_AngularDamping;
                Desc.m_LinearVelocity = LimitLength(Body.m_Velocity, MaxSpeed);
                Desc.m_AngularVelocity = LimitLength(Body.m_AngularVelocity, MaxSpin);
                Desc.m_UserData = ToUserData(Entity);

                Entities.push_back(Entity);
                Descs.push_back(Desc);
            }

            if (Descs.empty())
            {
                return;
            }

            std::vector<PhysicsBodyId> Ids(Descs.size());
            t_World.m_Scene->CreateBodies(Descs, Ids);

            for (size_t i = 0; i < Entities.size(); ++i)
            {
                t_Reg.Add<PhysicsBody>(Entities[i]).m_Id = Ids[i];
                t_World.m_Bodies.push_back({Entities[i], Ids[i]});
            }
        }

        /**
         * Destroy the bodies of entities that were destroyed, or that lost their
         * RigidBody, Collider or PhysicsBody. This also covers registry.Clear() when a level
         * loads. An entity that lost only its PhysicsBody has a new body by now (CreateBodiesSystem).
         * Reads: entity validity, RigidBody, Collider. Writes: PhysicsBody (removes), PhysicsWorld.
         */
        void RemoveStaleBodiesSystem(Fling::EntityStorage& t_Reg, PhysicsWorld& t_World)
        {
            std::vector<PhysicsBodyId> ToDestroy;

            // Keep the order of the remaining bodies, so that the result does not
            // depend on which body was removed
            auto IsStale = [&t_Reg, &ToDestroy](const PhysicsTrackedBody& t_Tracked)
            {
                const Fling::Entity Entity = t_Tracked.m_Entity;
                const PhysicsBody* Body = t_Reg.IsValid(Entity) ? t_Reg.TryGet<PhysicsBody>(Entity) : nullptr;
                const bool bIsItsBody = Body != nullptr && Body->m_Id == t_Tracked.m_Id;
                if (bIsItsBody && t_Reg.Has<RigidBody, Collider>(Entity))
                {
                    return false;
                }

                if (bIsItsBody)
                {
                    t_Reg.Remove<PhysicsBody>(Entity);
                }
                ToDestroy.push_back(t_Tracked.m_Id);
                return true;
            };
            t_World.m_Bodies.erase(std::remove_if(t_World.m_Bodies.begin(), t_World.m_Bodies.end(), IsStale),
                                   t_World.m_Bodies.end());

            if (!ToDestroy.empty())
            {
                t_World.m_Scene->DestroyBodies(ToDestroy);
            }
        }

        /**
         * Change the gameplay requests to provider requests, then clear the queue. A
         * force or a torque becomes an impulse of value * t_DeltaTime, so the
         * momentum that it adds does not depend on the frame rate or on the number
         * of steps. A request for an entity with no body is dropped.
         * Reads: PhysicsBody. Writes: PhysicsCommands (clears), PhysicsWorld.
         */
        void QueueCommandsSystem(Fling::EntityStorage& t_Reg,
                                 PhysicsWorld& t_World,
                                 PhysicsCommands& t_Commands,
                                 float t_DeltaTime)
        {
            for (const PhysicsCommand& Command : t_Commands.Requests)
            {
                const Fling::Entity Target = Command.m_Entity;
                if (!t_Reg.IsValid(Target) || !t_Reg.Has<PhysicsBody>(Target))
                {
                    continue;
                }

                PhysicsBodyCommand Out;
                Out.m_Body = t_Reg.Get<PhysicsBody>(Target).m_Id;
                switch (Command.m_Type)
                {
                case PhysicsCommandType::Force:
                    Out.m_Type = PhysicsBodyCommandType::Impulse;
                    Out.m_Value = Command.m_Value * t_DeltaTime;
                    break;
                case PhysicsCommandType::Impulse:
                    Out.m_Type = PhysicsBodyCommandType::Impulse;
                    Out.m_Value = Command.m_Value;
                    break;
                case PhysicsCommandType::Torque:
                    Out.m_Type = PhysicsBodyCommandType::AngularImpulse;
                    Out.m_Value = Command.m_Value * t_DeltaTime;
                    break;
                case PhysicsCommandType::SetLinearVelocity:
                    Out.m_Type = PhysicsBodyCommandType::SetLinearVelocity;
                    Out.m_Value = Command.m_Value;
                    break;
                }
                t_World.m_PendingCommands.push_back(Out);
            }

            t_Commands.Requests.clear();
        }

        /**
         * Run one step of t_DeltaTime (the tick's fixed delta). The waiting requests are
         * applied before it, and its contacts are collected. A delta of 0 or less runs no step.
         * Reads: PhysicsSettings. Writes: PhysicsWorld, t_OutContacts.
         * @return The number of steps that ran: 0 or 1
         */
        int32 StepSystem(PhysicsWorld& t_World,
                         const PhysicsSettings& t_Settings,
                         float t_DeltaTime,
                         std::vector<PhysicsContact>& t_OutContacts)
        {
            if (t_DeltaTime <= 0.0f)
            {
                return 0;
            }

            t_World.m_Scene->SetGravity(t_Settings.m_Gravity);
            if (!t_World.m_PendingCommands.empty())
            {
                t_World.m_Scene->ApplyCommands(t_World.m_PendingCommands);
                t_World.m_PendingCommands.clear();
            }

            t_World.m_Scene->Step(t_DeltaTime);
            t_World.m_Scene->ReadContacts(t_OutContacts);
            ++t_World.m_StepCount;
            return 1;
        }

        /**
         * Change the provider contacts to entity contacts. Each pair is kept one
         * time, with its largest impulse. A provider can report contacts in any
         * order (for example from several threads), so they are sorted first. The
         * result is in the same order for every provider and thread count.
         * Reads: t_Contacts. Writes: ContactEvents.
         */
        void ContactEventsSystem(std::vector<PhysicsContact>& t_Contacts, ContactEvents& t_Events)
        {
            t_Events.m_Contacts.clear();

            // Pairs are ordered as entities are (index first). The raw bits have the generation first,
            // so the order would change with how often each slot was used again.
            const auto Before = [](const uint64 t_L, const uint64 t_R)
            {
                return FromUserData(t_L) < FromUserData(t_R);
            };

            for (PhysicsContact& Contact : t_Contacts)
            {
                if (Before(Contact.m_UserDataB, Contact.m_UserDataA))
                {
                    std::swap(Contact.m_UserDataA, Contact.m_UserDataB);
                }
            }

            // By pair, then the largest impulse first, then by point, so that equal
            // impulses still give one fixed order. Stable: two contacts equal in all of these
            // keep the provider's order (std::sort may swap them, differently on each standard
            // library), and the first of each pair becomes the event.
            std::stable_sort(t_Contacts.begin(),
                             t_Contacts.end(),
                             [&Before](const PhysicsContact& t_L, const PhysicsContact& t_R)
                             {
                                 if (t_L.m_UserDataA != t_R.m_UserDataA)
                                 {
                                     return Before(t_L.m_UserDataA, t_R.m_UserDataA);
                                 }
                                 if (t_L.m_UserDataB != t_R.m_UserDataB)
                                 {
                                     return Before(t_L.m_UserDataB, t_R.m_UserDataB);
                                 }
                                 if (t_L.m_Impulse != t_R.m_Impulse)
                                 {
                                     return t_L.m_Impulse > t_R.m_Impulse;
                                 }
                                 for (int Axis = 0; Axis < 3; ++Axis)
                                 {
                                     if (t_L.m_Point[Axis] != t_R.m_Point[Axis])
                                     {
                                         return t_L.m_Point[Axis] < t_R.m_Point[Axis];
                                     }
                                 }
                                 return false;
                             });

            for (size_t i = 0; i < t_Contacts.size(); ++i)
            {
                const PhysicsContact& Contact = t_Contacts[i];
                const bool bNewPair = (i == 0) || Contact.m_UserDataA != t_Contacts[i - 1].m_UserDataA ||
                                      Contact.m_UserDataB != t_Contacts[i - 1].m_UserDataB;
                if (!bNewPair)
                {
                    continue;
                }

                ContactEvent Event;
                Event.m_A = (FromUserData(Contact.m_UserDataA));
                Event.m_B = (FromUserData(Contact.m_UserDataB));
                Event.m_Point = Contact.m_Point;
                Event.m_Impulse = Contact.m_Impulse;
                t_Events.m_Contacts.push_back(Event);
            }
        }

        /**
         * Copy the pose and velocity of each body that moved back to its entity.
         * Reads: PhysicsWorld. Writes: Transform, RigidBody.
         */
        void WriteBackSystem(Fling::EntityStorage& t_Reg, const PhysicsWorld& t_World, bool t_IncludeSleeping)
        {
            std::vector<PhysicsBodyState> States;
            t_World.m_Scene->ReadBodies(States, t_IncludeSleeping);

            for (const PhysicsBodyState& State : States)
            {
                const Fling::Entity Entity = FromUserData(State.m_UserData);
                if (!t_Reg.IsValid(Entity) || !t_Reg.Has<Transform, RigidBody>(Entity))
                {
                    continue;
                }

                Transform& Trans = t_Reg.Get<Transform>(Entity);
                Trans.Position = State.m_Position;
                Trans.Rotation = State.m_Rotation;

                RigidBody& Body = t_Reg.Get<RigidBody>(Entity);
                Body.m_Velocity = State.m_LinearVelocity;
                Body.m_AngularVelocity = State.m_AngularVelocity;
            }
        }
    } // namespace

    namespace Physics
    {
        void Tick(Fling::EntityStorage& t_Reg, float t_DeltaTime)
        {
            PhysicsWorld* World = t_Reg.TryGetSingleton<PhysicsWorld>();
            if (World == nullptr || !World->m_Scene)
            {
                return;
            }

            CreateBodiesSystem(t_Reg, *World);
            RemoveStaleBodiesSystem(t_Reg, *World);
            QueueCommandsSystem(t_Reg, *World, t_Reg.Singleton<PhysicsCommands>(), t_DeltaTime);

            std::vector<PhysicsContact> Contacts;
            const int32 Steps = StepSystem(*World, t_Reg.Singleton<PhysicsSettings>(), t_DeltaTime, Contacts);

            ContactEventsSystem(Contacts, t_Reg.Singleton<ContactEvents>());
            if (Steps > 0)
            {
                WriteBackSystem(t_Reg, *World, false);
            }
        }

        bool SaveState(const Fling::EntityStorage& t_Reg, PhysicsSnapshot& t_Out)
        {
            const PhysicsWorld* World = t_Reg.TryGetSingleton<PhysicsWorld>();
            if (World == nullptr || !World->m_Scene || !World->m_Scene->SaveState(t_Out.m_SceneState))
            {
                return false;
            }

            t_Out.m_StepCount = World->m_StepCount;
            t_Out.m_PendingCommands = World->m_PendingCommands;
            t_Out.m_Requests = t_Reg.TryGetSingleton<PhysicsCommands>()->Requests;
            return true;
        }

        bool RestoreState(Fling::EntityStorage& t_Reg, const PhysicsSnapshot& t_Snapshot)
        {
            PhysicsWorld* World = t_Reg.TryGetSingleton<PhysicsWorld>();
            if (World == nullptr || !World->m_Scene || !World->m_Scene->RestoreState(t_Snapshot.m_SceneState))
            {
                return false;
            }

            World->m_StepCount = t_Snapshot.m_StepCount;
            World->m_PendingCommands = t_Snapshot.m_PendingCommands;
            t_Reg.Singleton<PhysicsCommands>().Requests = t_Snapshot.m_Requests;

            // Sleeping bodies are not written back after a step, so write every body now
            WriteBackSystem(t_Reg, *World, true);
            return true;
        }
    } // namespace Physics
} // namespace Fling
