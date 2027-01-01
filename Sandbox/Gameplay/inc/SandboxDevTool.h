#pragma once

#include "DevTools/DevTool.h"

#if WITH_DEV_TOOLS
namespace Sandbox
{
    /**
     * The commands that only this game has, as an example for other games:
     * `fling look 90 -10` turns the mouse look camera. The game's Register adds it.
     */
    class SandboxDevTool final : public Fling::DevTool
    {
    public:
        void Register(Fling::DevTools& t_Tools) override;
    };
} // namespace Sandbox
#endif // WITH_DEV_TOOLS
