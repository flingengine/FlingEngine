#include "RemoteConnections.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <utility>

namespace Fling
{
    namespace
    {
        /** More connections than a person and a few agents need. */
        constexpr size_t MaxClients = 16;

        /** A client that sends more requests before it reads the answers must wait. */
        constexpr uint32 MaxInFlight = 256;

        /** A client that does not read its answers is closed. */
        constexpr size_t MaxUnsentBytes = 64 * 1024 * 1024;

        // The thread sleeps in the wait for the sockets, which a reply from another thread does not
        // end. So it looks for replies often while a client waits for one, and seldom when none does
        constexpr std::chrono::milliseconds BusyWait{2};
        constexpr std::chrono::milliseconds IdleWait{50};

        /** Every reply has the version and the id of its request (null if it had none that can be read). */
        String ErrorLine(const Json& t_Id, const int32 t_Code, const StringView t_Message)
        {
            Json Error = Json::Object();
            Error.Set("code", static_cast<int>(t_Code));
            Error.Set("message", t_Message);
            Json Reply = Json::Object();
            Reply.Set("jsonrpc", "2.0");
            Reply.Set("id", t_Id);
            Reply.Set("error", Error);
            return Reply.Dump(-1) + "\n";
        }

        String ResultLine(const Json& t_Id, const Json& t_Result)
        {
            Json Reply = Json::Object();
            Reply.Set("jsonrpc", "2.0");
            Reply.Set("id", t_Id);
            Reply.Set("result", t_Result);
            return Reply.Dump(-1) + "\n";
        }

        /** Compare in a time that does not tell how much of the token was right. */
        bool SameToken(const StringView t_A, const StringView t_B)
        {
            unsigned char Difference = t_A.size() == t_B.size() ? 0 : 1;
            for (size_t i = 0; i < t_A.size() && i < t_B.size(); ++i)
            {
                Difference |= static_cast<unsigned char>(t_A[i]) ^ static_cast<unsigned char>(t_B[i]);
            }
            return Difference == 0;
        }

        /** True if lists and objects nest deeper than MaxDepth. A copy of such a document can use up the stack. */
        bool IsTooDeep(const StringView t_Text)
        {
            uint32 Depth = 0;
            bool bInText = false;
            for (size_t i = 0; i < t_Text.size(); ++i)
            {
                const char Letter = t_Text[i];
                if (bInText)
                {
                    if (Letter == '\\')
                    {
                        ++i;
                    }
                    else if (Letter == '"')
                    {
                        bInText = false;
                    }
                }
                else if (Letter == '"')
                {
                    bInText = true;
                }
                else if (Letter == '[' || Letter == '{')
                {
                    if (++Depth > RemoteProtocol::MaxDepth)
                    {
                        return true;
                    }
                }
                else if ((Letter == ']' || Letter == '}') && Depth > 0)
                {
                    --Depth;
                }
            }
            return false;
        }
    } // namespace

    RemoteConnections::RemoteConnections(Socket t_Listener, String t_Token)
        : m_Listener(std::move(t_Listener)), m_Token(std::move(t_Token))
    {
    }

    void RemoteConnections::Run()
    {
        std::vector<Socket::WaitItem> Items;
        while (!m_StopRequested.load(std::memory_order_acquire))
        {
            bool bWaitsForReply = false;
            Items.clear();
            for (const Client& Each : m_Clients)
            {
                Items.push_back({.Target = &Each.Connection, .ToWrite = !Each.ToSend.empty()});
                bWaitsForReply = bWaitsForReply || Each.InFlight > 0;
            }
            Items.push_back({.Target = &m_Listener});
            Socket::Wait(Items, bWaitsForReply ? BusyWait : IdleWait);

            TakeReplies();
            for (size_t i = 0; i < m_Clients.size(); ++i)
            {
                if (Items[i].CanRead)
                {
                    ReadFrom(m_Clients[i]);
                }
                Flush(m_Clients[i]);
            }
            std::erase_if(m_Clients, [](const Client& t_Client) { return !t_Client.Connection.IsOpen(); });
            // Last: the items above are for the clients that were there before
            if (Items.back().CanRead)
            {
                AcceptClients();
            }
        }
        TakeReplies();
        for (Client& Each : m_Clients)
        {
            Flush(Each);
        }
        m_Clients.clear();
        m_Listener.Close();
    }

    void RemoteConnections::TakeReplies()
    {
        m_Replies->Drain(
            [this](Reply& t_Reply)
            {
                const auto Found =
                    std::find_if(m_Clients.begin(),
                                 m_Clients.end(),
                                 [&](const Client& t_Client) { return t_Client.Id == t_Reply.ClientId; });
                if (Found == m_Clients.end())
                {
                    return;
                }
                --Found->InFlight;
                if (!t_Reply.Answers)
                {
                    return;
                }
                try
                {
                    Found->ToSend += t_Reply.Ok ? ResultLine(t_Reply.Id, t_Reply.Result)
                                                : ErrorLine(t_Reply.Id, t_Reply.Code, t_Reply.Message);
                }
                catch (const std::exception&)
                {
                    Found->ToSend +=
                        ErrorLine(t_Reply.Id, RemoteProtocol::InternalError, "the answer has text that is not UTF-8");
                }
            });
    }

    void RemoteConnections::AcceptClients()
    {
        while (true)
        {
            Socket Connection = m_Listener.Accept();
            if (!Connection.IsOpen())
            {
                return;
            }
            // One too many is closed again
            if (m_Clients.size() < MaxClients)
            {
                Client New;
                New.Id = m_NextClientId++;
                New.Connection = std::move(Connection);
                m_Clients.push_back(std::move(New));
            }
        }
    }

    void RemoteConnections::ReadFrom(Client& t_Client)
    {
        char Buffer[16 * 1024];
        while (t_Client.Connection.IsOpen() && !t_Client.CloseAfterSend)
        {
            size_t Got = 0;
            const Socket::IoResult Result = t_Client.Connection.Read(Buffer, sizeof(Buffer), Got);
            if (Result == Socket::IoResult::WouldBlock)
            {
                return;
            }
            if (Result == Socket::IoResult::Closed)
            {
                t_Client.Connection.Close();
                return;
            }
            // Only the new bytes can have the end of a line
            size_t Search = t_Client.Received.size();
            t_Client.Received.append(Buffer, Got);
            size_t Start = 0;
            for (size_t End = t_Client.Received.find('\n', Search); End != String::npos && !t_Client.CloseAfterSend;
                 End = t_Client.Received.find('\n', Start))
            {
                HandleLine(t_Client, StringView(t_Client.Received).substr(Start, End - Start));
                Start = End + 1;
            }
            t_Client.Received.erase(0, Start);
            const size_t Limit = t_Client.HasSaidHello ? RemoteProtocol::MaxLineBytes : RemoteProtocol::MaxHelloBytes;
            if (t_Client.Received.size() > Limit)
            {
                Refuse(t_Client,
                       Json(),
                       RemoteProtocol::InvalidRequest,
                       "the line is longer than " + std::to_string(Limit) + " bytes",
                       true);
            }
        }
    }

    void RemoteConnections::HandleLine(Client& t_Client, StringView t_Line)
    {
        while (!t_Line.empty() && (t_Line.back() == '\r' || t_Line.back() == ' '))
        {
            t_Line.remove_suffix(1);
        }
        if (t_Line.empty())
        {
            return;
        }
        // Before hello, every mistake ends the connection: a web page that sends HTTP here gets nowhere
        const bool bIsNew = !t_Client.HasSaidHello;
        Json Request;
        String ParseError;
        if (IsTooDeep(t_Line))
        {
            Refuse(t_Client, Json(), RemoteProtocol::InvalidRequest, "the request nests too deep", bIsNew);
            return;
        }
        if (!Json::TryParse(t_Line, Request, ParseError))
        {
            Refuse(t_Client, Json(), RemoteProtocol::ParseError, "not valid JSON: " + ParseError, bIsNew);
            return;
        }
        const Json Id = Request.Get("id");
        const bool bIdIsValid = Id.IsNull() || Id.IsNumber() || Request.IsString("id");
        if (!Request.IsObject() || Request.GetString("jsonrpc") != "2.0" || !Request.IsString("method") || !bIdIsValid)
        {
            Refuse(t_Client,
                   bIdIsValid ? Id : Json(),
                   RemoteProtocol::InvalidRequest,
                   "a request is one object: {\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"...\",\"params\":{...}}",
                   bIsNew);
            return;
        }
        if (bIsNew)
        {
            HandleHello(t_Client, Request);
            return;
        }
        if (t_Client.InFlight >= MaxInFlight)
        {
            Refuse(t_Client, Id, RemoteProtocol::NotPossible, "too many requests wait for an answer");
            return;
        }

        // A request with no id is a notification: it runs, and nobody gets an answer
        const bool bAnswers = Request.Contains("id");
        ++t_Client.InFlight;
        RemoteReply OnReply(
            [Replies = std::weak_ptr<Outbox>(m_Replies), ClientId = t_Client.Id, Id, bAnswers](
                const bool t_Ok, const int32 t_Code, String t_Message, Json t_Result)
            {
                if (const std::shared_ptr<Outbox> Target = Replies.lock())
                {
                    Target->Push(
                        Reply{ClientId, Id, bAnswers, t_Ok, t_Code, std::move(t_Message), std::move(t_Result)});
                }
            });
        m_Requests.Push(RemoteRequest{Request.GetString("method"), Request.Get("params"), std::move(OnReply)});
    }

    void RemoteConnections::HandleHello(Client& t_Client, const Json& t_Request)
    {
        const Json Id = t_Request.Get("id");
        const bool bIsHello = t_Request.GetString("method") == RemoteProtocol::HelloMethod;
        if (!bIsHello || !SameToken(t_Request.Get("params").GetString("token"), m_Token))
        {
            Refuse(t_Client,
                   Id,
                   RemoteProtocol::NotAuthorized,
                   bIsHello ? "the token is not the one of this session"
                            : "the first request must be hello, with the token of the session file",
                   true);
            return;
        }
        t_Client.HasSaidHello = true;
        Json Result = Json::Object();
        Result.Set("protocol", static_cast<int>(RemoteProtocol::Version));
        t_Client.ToSend += ResultLine(Id, Result);
    }

    void RemoteConnections::Refuse(
        Client& t_Client, const Json& t_Id, const int32 t_Code, const StringView t_Message, const bool t_Close)
    {
        t_Client.ToSend += ErrorLine(t_Id, t_Code, t_Message);
        t_Client.CloseAfterSend = t_Client.CloseAfterSend || t_Close;
    }

    void RemoteConnections::Flush(Client& t_Client)
    {
        size_t Sent = 0;
        while (t_Client.Connection.IsOpen() && Sent < t_Client.ToSend.size())
        {
            size_t Written = 0;
            const Socket::IoResult Result =
                t_Client.Connection.Write(t_Client.ToSend.data() + Sent, t_Client.ToSend.size() - Sent, Written);
            Sent += Written;
            if (Result == Socket::IoResult::WouldBlock)
            {
                break;
            }
            if (Result == Socket::IoResult::Closed)
            {
                t_Client.Connection.Close();
            }
        }
        t_Client.ToSend.erase(0, Sent);
        if ((t_Client.CloseAfterSend && t_Client.ToSend.empty()) || t_Client.ToSend.size() > MaxUnsentBytes)
        {
            t_Client.Connection.Close();
        }
    }
} // namespace Fling
