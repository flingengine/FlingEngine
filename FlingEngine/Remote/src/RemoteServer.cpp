#include "FlingPaths.h"
#include "Logger.h"
#include "RemoteConnections.h"
#include "RemoteServer.h"
#include "RemoteSession.h"
#include "Threading/Thread.h"

#include <filesystem>

namespace Fling
{
    RemoteServer::RemoteServer() = default;

    RemoteServer::~RemoteServer()
    {
        Stop();
    }

    bool RemoteServer::Start(const RemoteServerDesc& t_Desc, String& t_OutError)
    {
        Stop();
        uint16 Port = 0;
        Socket Listener = Socket::Listen(t_Desc.Port, Port, t_OutError);
        if (!Listener.IsOpen())
        {
            return false;
        }
        const RemoteSession Session{Port, RemoteSession::MakeToken()};
        const String Path = RemoteSession::PathFor(
            t_Desc.SessionFolder.empty() ? RemoteSession::DefaultFolder() : t_Desc.SessionFolder, Port);
        if (!Session.Save(Path, t_OutError))
        {
            return false;
        }
        m_Port = Port;
        m_SessionPath = Path;
        m_Connections = std::make_unique<RemoteConnections>(std::move(Listener), Session.Token);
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
            m_Connections->DrainRequests([this](const RemoteRequest& t_Request)
                                         { m_Commands.Run(t_Request.Method, t_Request.Params, t_Request.Reply); });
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
