#pragma once

namespace Fling
{
    class ModuleRegistration;
    class RemoteCommands;

    /**
     * Adds the Graphics module's component types (MeshRenderer, the lights, and the
     * RenderSnapshot) and systems (Graphics.PublishSnapshot). Engine::Startup calls it before
     * World::Init.
     */
    void RegisterGraphics(ModuleRegistration& t_Modules);

#if WITH_DEV_TOOLS
    /** Adds the remote control commands that need the renderer: camera and screenshot. */
    void RegisterGraphicsCommands(RemoteCommands& t_Commands);
#endif
} // namespace Fling
