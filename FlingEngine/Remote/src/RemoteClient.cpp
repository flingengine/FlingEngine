#include "RemoteClient.h"
#include "RemoteProtocol.h"
#include "TcpSocket.h"

#include <array>
#include <optional>
#include <span>
#include <utility>

namespace Fling
{
    RemoteClient::RemoteClient() = default;
    RemoteClient::~RemoteClient() = default;

    bool RemoteClient::Open(const uint16 t_Port, String& t_OutError)
    {
        m_Received.clear();
        m_Socket.reset();
        std::optional<TcpSocket> Made = TcpSocket::Connect({IpAddress::Loopback(), t_Port}, t_OutError);
        if (!Made)
        {
            return false;
        }
        const auto GiveUp = std::chrono::steady_clock::now() + m_Timeout;
        SocketResult Result = Made->FinishConnect(t_OutError);
        while (Result == SocketResult::WouldBlock)
        {
            const auto Left = GiveUp - std::chrono::steady_clock::now();
            if (Left.count() <= 0)
            {
                t_OutError = "could not connect to " + Made->RemoteEndpoint().ToString() + " in time";
                return false;
            }
            Made->Wait(Left);
            Result = Made->FinishConnect(t_OutError);
        }
        if (Result != SocketResult::Ok)
        {
            return false;
        }
        m_Socket = std::make_unique<TcpSocket>(std::move(*Made));
        return true;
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
        std::span<const uint8> Rest(reinterpret_cast<const uint8*>(t_Text.data()), t_Text.size());
        const auto GiveUp = std::chrono::steady_clock::now() + m_Timeout;
        while (m_Socket && !Rest.empty())
        {
            SocketResult Result = SocketResult::Ok;
            Rest = Rest.subspan(m_Socket->Send(Rest, Result));
            const auto Left = GiveUp - std::chrono::steady_clock::now();
            if ((Result != SocketResult::Ok && Result != SocketResult::WouldBlock) || Left.count() <= 0)
            {
                return false;
            }
            if (Result == SocketResult::WouldBlock)
            {
                m_Socket->Wait(Left, TcpWait::Send);
            }
        }
        return Rest.empty();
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
            const auto Left = GiveUp - std::chrono::steady_clock::now();
            if (!m_Socket || Left.count() <= 0)
            {
                return false;
            }
            m_Socket->Wait(Left);
            std::array<uint8, 16 * 1024> Buffer;
            SocketResult Result = SocketResult::Ok;
            const size_t Got = m_Socket->Receive(Buffer, Result);
            m_Received.append(reinterpret_cast<const char*>(Buffer.data()), Got);
            if (Result != SocketResult::Ok && Result != SocketResult::WouldBlock)
            {
                m_Socket.reset();
            }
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
        Result.Error = m_Socket ? "the game did not answer in " + std::to_string(m_Timeout.count() / 1000) + " s"
                                : String("the game closed the connection");
        return Result;
    }
} // namespace Fling
