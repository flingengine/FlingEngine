#pragma once

#include "AudioDemo.h"
#include "Ecs/SimTime.h"
#include "Ecs/SystemBase.h"
#include "SandboxSystemsFwd.h"

namespace Sandbox
{
    /** Moves each Orbiter on its circle, but not while the AudioDemo menu is open. */
    class OrbiterSystem final : public Fling::System<OrbiterSystem,
                                                     Fling::Access<Fling::Read<Fling::SimTime>,
                                                                   Fling::Read<AudioDemo>,
                                                                   Fling::Write<Orbiter>,
                                                                   Fling::Write<Fling::Transform>>>
    {
    public:
        static constexpr Fling::SystemInfo Info{
            .Name = "Sandbox.Orbiter", .In = Fling::Order::Simulation, .After = Fling::SystemOf<MoverSystem>};

        void FixedUpdate(Context& ctx) const;
    };
} // namespace Sandbox
