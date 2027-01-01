#pragma once

#include "DevTools/DevTool.h"

#if WITH_DEV_TOOLS
#include "DevTools/DevCommands.h"
#include "FlingTypes.h"

#include <functional>
#include <vector>

namespace Fling
{
    class World;

    /**
     * What the editor's menus do, as commands: play and stop, pause, resume and step, open and save a
     * level. Also assets, the files that a level can use, and log.
     */
    class SessionDevTool final : public DevTool
    {
    public:
        void Register(DevTools& t_Tools) override;

        /** Answers the commands that waited for this frame. */
        void OnFrame() override;

    private:
        /** A command whose answer comes when the world has done what it asked for. */
        struct Waiting
        {
            DevReply Reply;

            /** True when it is done. */
            std::function<bool(const World&)> IsDone;

            /** Why it can no longer be done. Empty while it can. */
            std::function<String(const World&)> WhyNot;
        };

        void Play(const DevReply& t_Reply);
        void Stop(const DevReply& t_Reply);
        void Pause(bool t_Pause, const DevReply& t_Reply);
        void Step(uint64 t_Ticks, const DevReply& t_Reply);

        /** False, with the answer sent, if the world does not play. */
        bool RequirePlay(const DevReply& t_Reply) const;

        World* m_World = nullptr;

        std::vector<Waiting> m_Waiting;
    };
} // namespace Fling
#endif // WITH_DEV_TOOLS
