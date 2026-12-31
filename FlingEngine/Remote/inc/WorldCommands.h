#pragma once

namespace Fling
{
    class RemoteCommands;
    class World;

    /**
     * The commands that need only the Engine module: status, types, entities, get, spawn, move,
     * set and destroy. The world must live longer than the last RemoteServer::Pump.
     */
    void RegisterWorldCommands(RemoteCommands& t_Commands, World& t_World);
} // namespace Fling
