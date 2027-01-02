#pragma once

#include "AudioGameAPI.h"
#include "DevTools/DevTool.h"

#include <functional>

#if WITH_DEV_TOOLS
namespace Fling
{
    class RunControls;

    /** The command "volume": the master volume of the user, as the slider of the editor. */
    class AUDIOGAME_API AudioDevTool final : public DevTool
    {
    public:
        /** Gives the controls of the run, or null when there are none yet: the tools are made before them. */
        using GetControls = std::function<RunControls*()>;

        explicit AudioDevTool(GetControls t_GetControls);

        void Register(DevTools& t_Tools) override;

    private:
        GetControls m_GetControls;
    };
} // namespace Fling
#endif // WITH_DEV_TOOLS
