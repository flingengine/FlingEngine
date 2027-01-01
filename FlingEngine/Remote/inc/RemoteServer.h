#pragma once

#include "FlingTypes.h"
#include "Strings/String.h"

#include <memory>

namespace Fling
{
    class DevCommands;
    class RemoteConnections;
    class Thread;

    struct RemoteServerDesc
    {
        /** The port on 127.0.0.1. 0: any free one. */
        uint16 Port = 0;

        /** The folder for the session file. Empty: RemoteSession::DefaultFolder(). */
        String SessionFolder;
    };

    /**
     * Lets programs on this computer call commands in the running game (Skills/remote-control.md).
     *
     * One thread owns the sockets: it reads and checks the requests, and writes the replies, so a
     * client that is slow or silent costs the frames nothing. The commands run on the main
     * thread, in Pump, which starts no new one after MaxPumpTimeNs. One command is never cut in
     * two, so it must be short. Only 127.0.0.1 is open, and each run has a new
     * random token, in a file that only this user can read (RemoteSession).
     */
    class RemoteServer
    {
    public:
        /** @param t_Commands  What a client can call (DevTools::Commands). It lives longer, and does not change after
         * Start. */
        explicit RemoteServer(const DevCommands& t_Commands);

        /** Stops first. */
        ~RemoteServer();

        RemoteServer(const RemoteServer&) = delete;
        RemoteServer& operator=(const RemoteServer&) = delete;

        /** A frame starts no new command after this time. One always runs. */
        static constexpr int64 MaxPumpTimeNs = 1'000'000;

        /** Open the port, write the session file, and start the thread. False, with the reason, if one fails. */
        bool Start(const RemoteServerDesc& t_Desc, String& t_OutError);

        /** Main thread, once per frame: run the commands that came in. Those with no time left run in the next frame.
         */
        void Pump();

        /** Close the connections and the port, and delete the session file. A request with no reply gets none. */
        void Stop();

        /** The port it listens on. 0 when it does not run. */
        uint16 GetPort() const { return m_Port; }

        /** The session file, for a client's --session. */
        const String& GetSessionPath() const { return m_SessionPath; }

    private:
        const DevCommands& m_Commands;
        std::unique_ptr<RemoteConnections> m_Connections;
        std::shared_ptr<Thread> m_Thread;
        uint16 m_Port = 0;
        String m_SessionPath;
    };
} // namespace Fling
