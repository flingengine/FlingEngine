#pragma once

#include "AudioComponents.h"
#include "AudioDemo.h"
#include "Components/InputState.h"
#include "Ecs/SystemBase.h"
#include "SandboxSystemsFwd.h"

namespace Sandbox
{
    /**
     * The keys of a level with an AudioDemo: C (or the left trigger button) plays a one-shot sound, and P (or the right
     * one) opens and closes the pause menu. The menu holds the Effects bus and plays its own music on top. A click of
     * the menu is on the Ui bus, so it is heard while the menu is open.
     */
    class AudioDemoSystem final : public Fling::System<AudioDemoSystem,
                                                       Fling::Access<Fling::Read<Fling::InputState>,
                                                                     Fling::Read<Fling::Transform>,
                                                                     Fling::Write<AudioDemo>,
                                                                     Fling::Write<Fling::AudioPause>,
                                                                     Fling::Write<Fling::MusicOverlay>,
                                                                     Fling::Append<Fling::AudioCues>>>
    {
    public:
        static constexpr Fling::SystemInfo Info{
            .Name = "Sandbox.AudioDemo", .In = Fling::Order::Simulation, .Before = Fling::SystemOf<OrbiterSystem>};

        void FixedUpdate(Context& ctx) const;
    };
} // namespace Sandbox
