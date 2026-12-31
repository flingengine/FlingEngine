#include "RemoteClient.h"
#include "RemoteProtocol.h"
#include "Socket.h"

#include <utility>

namespace Fling
{
    RemoteClient::RemoteClient() = default;
    RemoteClient::~RemoteClient() = default;

    bool RemoteClient::Open(const uint16 t_Port, String& t_OutError)
    {
        m_Received.clear();
        m_Socket = std::make_unique<Socket>(Socket::Connect(t_Port, t_OutError));
        return m_Socket->IsOpen();
    }

    bool RemoteClient::Connect(const RemoteSession& t_Session, String& t_OutError)
    {
        if (!Open(t_Session.Port, t_OutError))
        {
            return false;
        }
        Json Params = Json::Object();
        Params.Set("token", t_Session.Token);
        const RemoteResult Hello = Call(RemoteProtocol::HelloMethod, Params);
        if (!Hello.Ok())
        {
            t_OutError = Hello.Error;
            return false;
        }
        const int64 Version = Hello.Value.GetInt64("protocol");
        if (Version != RemoteProtocol::Version)
        {
            t_OutError = "the game has version " + std::to_string(Version) + " of the protocol, and this tool has " +
                         std::to_string(RemoteProtocol::Version) + ". Build both from the same source";
            return false;
        }
        return true;
    }

    bool RemoteClient::Send(const StringView t_Text)
    {
        size_t Sent = 0;
        const auto GiveUp = std::chrono::steady_clock::now() + m_Timeout;
        while (m_Socket && m_Socket->IsOpen() && Sent < t_Text.size())
        {
            size_t Written = 0;
            const Socket::IoResult Result = m_Socket->Write(t_Text.data() + Sent, t_Text.size() - Sent, Written);
            Sent += Written;
            if (Result == Socket::IoResult::Closed || std::chrono::steady_clock::now() > GiveUp)
            {
                return false;
            }
            if (Result == Socket::IoResult::WouldBlock)
            {
                std::vector<Socket::WaitItem> Items{{.Target = m_Socket.get(), .ToWrite = true}};
                Socket::Wait(Items, std::chrono::milliseconds(50));
            }
        }
        return Sent == t_Text.size();
    }

    bool RemoteClient::ReadLine(String& t_OutLine)
    {
        const auto GiveUp = std::chrono::steady_clock::now() + m_Timeout;
        size_t Search = 0;
        while (true)
        {
            if (const size_t End = m_Received.find('\n', Search); End != String::npos)
            {
                t_OutLine = m_Received.substr(0, End);
                m_Received.erase(0, End + 1);
                return true;
            }
            Search = m_Received.size();
            const auto Left =
                std::chrono::duration_cast<std::chrono::milliseconds>(GiveUp - std::chrono::steady_clock::now());
            if (!m_Socket || !m_Socket->IsOpen() || Left.count() <= 0)
            {
                return false;
            }
            std::vector<Socket::WaitItem> Items{{.Target = m_Socket.get()}};
            Socket::Wait(Items, Left);
            char Buffer[16 * 1024];
            size_t Got = 0;
            if (m_Socket->Read(Buffer, sizeof(Buffer), Got) == Socket::IoResult::Closed)
            {
                m_Socket->Close();
            }
            m_Received.append(Buffer, Got);
        }
    }

    RemoteResult RemoteClient::Call(const StringView t_Method, const Json& t_Params)
    {
        const int64 Id = m_NextId++;
        Json Request = Json::Object();
        Request.Set("jsonrpc", "2.0");
        Request.SetInt64("id", Id);
        Request.Set("method", t_Method);
        Request.Set("params", t_Params);

        RemoteResult Result;
        const bool bSent = Send(Request.Dump(-1) + "\n");
        String Line;
        while (bSent && ReadLine(Line))
        {
            Json Reply;
            String ParseError;
            if (!Json::TryParse(Line, Reply, ParseError))
            {
                Result.Error = "the answer is not valid JSON: " + ParseError;
                return Result;
            }
            // An answer to a call that ran out of time comes late. An error with no id is for this request
            if (Reply.GetInt64("id", Id) != Id)
            {
                continue;
            }
            if (Reply.Contains("result"))
            {
                Result.State = RemoteResult::Status::Ok;
                Result.Value = Reply.Get("result");
                return Result;
            }
            const Json Error = Reply.Get("error");
            Result.State = RemoteResult::Status::Refused;
            Result.Code = Error.GetInt("code");
            Result.Error = Error.GetString("message", "the game gave an error with no message");
            return Result;
        }
        Result.Error = m_Socket && m_Socket->IsOpen()
                           ? "the game did not answer in " + std::to_string(m_Timeout.count() / 1000) + " s"
                           : String("the game closed the connection");
        return Result;
    }
} // namespace Fling
