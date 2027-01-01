#pragma once

#include "ExecMode.h"
#include "FlingTypes.h"

// Not in shipping builds (see WITH_DEV_TOOLS in Core/CMakeLists.txt)
#if WITH_DEV_TOOLS
namespace Fling
{
    class DevTools;
    class EntityStorage;
    class TypeRegistry;

    /** The simulation between two ticks, to read. Do not keep it: the next tick changes what it refers to. */
    struct WorldView
    {
        const EntityStorage& Storage;
        const TypeRegistry& Types;

        /** The last tick that ran. */
        uint64 Tick = 0;

        /** How the ticks run now. */
        uint32 SimHz = 0;
        ExecMode Exec = ExecMode::Direct;

        bool IsPlaying = false;
        bool IsPaused = false;
    };

    /**
     * A tool for the people who make the game, and for their agents: a set of commands, a watch on
     * a value, a check of the simulation. The engine's own tools are made with it, and a game makes
     * its own in the same way:
     *
     *   class WaveDevTool final : public DevTool
     *   {
     *       void Register(DevTools& t_Tools) override { t_Tools.Commands().Add({.Name = "wave", ...}); }
     *   };
     *
     *   void MyGame::Register(ModuleRegistration& t_Modules)
     *   {
     *   #if WITH_DEV_TOOLS
     *       t_Modules.DevTool<WaveDevTool>();
     *   #endif
     *   }
     *
     * Each world makes one instance and keeps it until the world is destroyed. A tool never changes the
     * simulation by itself: it asks for that with DevTools::RequestEdit, so that a recording has the change.
     */
    class DevTool
    {
    public:
        DevTool() = default;
        DevTool(const DevTool&) = delete;
        DevTool& operator=(const DevTool&) = delete;
        virtual ~DevTool() = default;

        /** Main thread, once, in World::Init: add the commands. t_Tools lives longer than the tool, so keep it. */
        virtual void Register(DevTools& t_Tools) = 0;

        /** Main thread, once per frame, before the frame shows its ticks. */
        virtual void OnFrame() {}

        /**
         * Right after each tick, on the thread that runs the ticks (not the main thread in Threaded
         * play). The next tick waits for it, so keep it short.
         */
        virtual void OnTick(const WorldView& t_View) { (void)t_View; }
    };
} // namespace Fling
#endif // WITH_DEV_TOOLS
