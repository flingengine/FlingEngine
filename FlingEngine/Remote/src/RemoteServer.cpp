#include "FlingPaths.h"
#include "Logger.h"
#include "RemoteConnections.h"
#include "RemoteServer.h"
#include "RemoteSession.h"
#include "TcpListener.h"
#include "Threading/Thread.h"

#include <filesystem>
#include <optional>

namespace Fling
{
    RemoteServer::RemoteServer(const DevCommands& t_Commands) : m_Commands(t_Commands)
    {
    }

    RemoteServer::~RemoteServer()
    {
        Stop();
    }

    bool RemoteServer::Start(const RemoteServerDesc& t_Desc, String& t_OutError)
    {
        Stop();
        std::optional<TcpListener> Listener =
            TcpListener::Open({.Local = {IpAddress::Loopback(), t_Desc.Port}}, t_OutError);
        if (!Listener)
        {
            return false;
        }
        const uint16 Port = Listener->LocalEndpoint().Port;
        const RemoteSession Session{Port, RemoteSession::MakeToken()};
        const String Path = RemoteSession::PathFor(
            t_Desc.SessionFolder.empty() ? RemoteSession::DefaultFolder() : t_Desc.SessionFolder, Port);
        if (!Session.Save(Path, t_OutError))
        {
            return false;
        }
        m_Port = Port;
        m_SessionPath = Path;
        m_Connections = std::make_unique<RemoteConnections>(std::move(*Listener), Session.Token, m_Commands);
        m_Thread = Thread::Create(ThreadDesc{.Name = "Remote Control"},
                                  [Connections = m_Connections.get()]() { Connections->Run(); });
        if (!m_Thread)
        {
            t_OutError = "cannot start the remote control thread";
            Stop();
            return false;
        }
        F_LOG_TRACE("Remote control: 127.0.0.1:{}, session file {}", m_Port, m_SessionPath);
        return true;
    }

    void RemoteServer::Pump()
    {
        if (m_Connections)
        {
            m_Connections->RunRequests(MaxPumpTimeNs);
        }
    }

    void RemoteServer::Stop()
    {
        if (!m_Connections)
        {
            return;
        }
        m_Connections->RequestStop();
        if (m_Thread)
        {
            m_Thread->Join();
            m_Thread.reset();
        }
        m_Connections.reset();
        std::error_code Ignored;
        std::filesystem::remove(PathFromUtf8(m_SessionPath), Ignored);
        m_SessionPath.clear();
        m_Port = 0;
    }
} // namespace Fling
