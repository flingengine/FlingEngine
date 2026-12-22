#include "Physics.h"
#include "Systems/PhysicsStepSystem.h"

#include <memory>
#include <utility>

namespace Fling
{
    void PhysicsStepSystem::OnPlayBegin(Context& ctx) const
    {
        EntityStorage& Storage = ctx.RawStorage();
        if (std::shared_ptr<PhysicsProvider> Provider = Physics::GetProvider(Storage))
        {
            const PhysicsSettings Settings = Storage.Singleton<PhysicsSettings>();
            Physics::ShutdownWorld(Storage);
            Physics::InitWorld(Storage, std::move(Provider), Settings);
        }
    }

    void PhysicsStepSystem::FixedUpdate(Context& ctx) const
    {
        Physics::Tick(ctx.RawStorage(), ctx.Singleton<const SimTime>().DeltaSeconds());
    }
} // namespace Fling
