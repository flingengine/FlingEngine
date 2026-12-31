#pragma once

#include "DevTools/DevTool.h"

#if WITH_DEV_TOOLS
namespace Fling
{
    /** The commands that need the renderer: camera and screenshot. */
    class GraphicsDevTool final : public DevTool
    {
    public:
        void Register(DevTools& t_Tools) override;
    };
} // namespace Fling
#endif // WITH_DEV_TOOLS
