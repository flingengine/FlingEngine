#include "PlatformTime.h"
#include "RemoteConnections.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <utility>

namespace Fling
{
    namespace
    {
        /** More tools than a person and a few agents need. */
        constexpr size_t MaxClients = 16;

        /** Connections with no hello yet. Apart from the others, so that programs with no token do not take their
         * places. */
        constexpr size_t MaxStrangers = 16;

        /** For hello, and for a client to read why it is closed. */
        constexpr std::chrono::seconds MaxPatience{5};

        // A client that has this much to read or to wait for gets no more: its next requests stay in the socket
        constexpr uint32 MaxInFlight = 32;
        constexpr size_t MaxUnsentBytes = 1024 * 1024;

        // One turn of a client
        constexpr size_t MaxReadBytes = 64 * 1024;
        constexpr int MaxLines = 32;
        constexpr int MaxAccepts = 8;

        constexpr std::chrono::milliseconds AcceptRetry{100};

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
            return Reply.DumpSafe() + "\n";
        }

        String ResultLine(const Json& t_Id, const Json& t_Result)
        {
            Json Reply = Json::Object();
            Reply.Set("jsonrpc", "2.0");
            Reply.Set("id", t_Id);
            Reply.Set("result", t_Result);
            return Reply.DumpSafe() + "\n";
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

    RemoteConnections::RemoteConnections(Socket t_Listener, String t_Token, const DevCommands& t_Commands)
        : m_Listener(std::move(t_Listener)), m_Token(std::move(t_Token)), m_Commands(t_Commands)
    {
    }

    void RemoteConnections::RunRequests(const int64 t_MaxNs)
    {
        m_Requests.Drain([this](RemoteRequest& t_Request) { m_WaitingRequests.push_back(std::move(t_Request)); });
        const int64 StartNs = PlatformTime::SteadyNanoseconds();
        while (!m_WaitingRequests.empty())
        {
            const RemoteRequest Next = std::move(m_WaitingRequests.front());
            m_WaitingRequests.pop_front();
            DevCommands::Run(*Next.Command, Next.Params, Next.Reply);
            if (PlatformTime::SteadyNanoseconds() - StartNs >= t_MaxNs)
            {
                return;
            }
        }
    }

    void RemoteConnections::Run()
    {
        std::vector<Socket::WaitItem> Items;
        while (!m_StopRequested.load(std::memory_order_acquire))
        {
            std::chrono::milliseconds Wait = IdleWait;
            Items.clear();
            for (const Client& Each : m_Clients)
            {
                const bool bCanServe = CanServe(Each);
                Items.push_back({.Target = &Each.Connection, .ToRead = bCanServe, .ToWrite = !Each.ToSend.empty()});
                if (bCanServe && Each.HasLine())
                {
                    // The rest of its last turn
                    Wait = std::chrono::milliseconds(0);
                }
                else if (Each.InFlight > 0)
                {
                    Wait = std::min(Wait, BusyWait);
                }
            }
            Items.push_back({.Target = &m_Listener, .ToRead = Clock::now() >= m_AcceptAfter});
            Socket::Wait(Items, Wait);

            TakeReplies();
            for (size_t i = 0; i < m_Clients.size(); ++i)
            {
                try
                {
                    Serve(m_Clients[i], Items[i]);
                }
                catch (const std::exception&)
                {
                    // Such as no memory for what this client wants. It must not end the game
                    m_Clients[i].Connection.Close();
                }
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
                    Found->Connection.Close();
                }
            });
    }

    size_t RemoteConnections::CountClients(const bool t_HasSaidHello) const
    {
        return static_cast<size_t>(std::count_if(m_Clients.begin(),
                                                 m_Clients.end(),
                                                 [&](const Client& t_Client)
                                                 { return t_Client.HasSaidHello == t_HasSaidHello; }));
    }

    void RemoteConnections::AcceptClients()
    {
        for (int i = 0; i < MaxAccepts; ++i)
        {
            Socket Connection = m_Listener.Accept();
            if (!Connection.IsOpen())
            {
                if (i == 0)
                {
                    m_AcceptAfter = Clock::now() + AcceptRetry;
                }
                return;
            }
            // One too many takes the place of the oldest: a tool says hello at once, so the oldest is not a tool
            if (CountClients(false) >= MaxStrangers)
            {
                m_Clients.erase(std::find_if(
                    m_Clients.begin(), m_Clients.end(), [](const Client& t_Client) { return !t_Client.HasSaidHello; }));
            }
            Client New;
            New.Id = m_NextClientId++;
            New.Connection = std::move(Connection);
            New.Deadline = Clock::now() + MaxPatience;
            m_Clients.push_back(std::move(New));
        }
    }

    bool RemoteConnections::CanServe(const Client& t_Client)
    {
        return t_Client.Connection.IsOpen() && !t_Client.CloseAfterSend && t_Client.InFlight < MaxInFlight &&
               t_Client.ToSend.size() < MaxUnsentBytes;
    }

    void RemoteConnections::Serve(Client& t_Client, const Socket::WaitItem& t_Ready)
    {
        if (t_Ready.CanRead && t_Ready.HasFailed && !CanServe(t_Client))
        {
            // Nobody is there to read the answers
            t_Client.Connection.Close();
            return;
        }
        if (t_Ready.CanRead && CanServe(t_Client))
        {
            ReadFrom(t_Client);
        }
        HandleLines(t_Client);
        Flush(t_Client);
        if (Clock::now() >= t_Client.Deadline)
        {
            t_Client.Connection.Close();
        }
    }

    void RemoteConnections::ReadFrom(Client& t_Client)
    {
        char Buffer[16 * 1024];
        // Not past a whole line: the lines that are here go first, also when the connection ends after them
        for (size_t Total = 0; Total < MaxReadBytes && !t_Client.HasLine();)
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
            t_Client.Received.append(Buffer, Got);
            Total += Got;
        }
    }

    void RemoteConnections::HandleLines(Client& t_Client)
    {
        size_t Start = 0;
        for (int i = 0; i < MaxLines && CanServe(t_Client); ++i)
        {
            const size_t End = t_Client.Received.find('\n', Start);
            const size_t Size = (End == String::npos ? t_Client.Received.size() : End) - Start;
            const size_t Limit = t_Client.HasSaidHello ? RemoteProtocol::MaxLineBytes : RemoteProtocol::MaxHelloBytes;
            if (Size > Limit)
            {
                Refuse(t_Client,
                       Json(),
                       RemoteProtocol::InvalidRequest,
                       "the line is longer than " + std::to_string(Limit) + " bytes",
                       true);
                break;
            }
            if (End == String::npos)
            {
                break;
            }
            HandleLine(t_Client, StringView(t_Client.Received).substr(Start, Size));
            Start = End + 1;
        }
        t_Client.Received.erase(0, Start);
    }

    void RemoteConnections::HandleLine(Client& t_Client, StringView t_Line)
    {
        while (!t_Line.empty() && (t_Line.back() == '\r' || t_Line.back() == ' '))
        {
            t_Line.remove_suffix(1);
        }
        // Before hello, every mistake ends the connection: a web page that sends HTTP here gets nowhere
        const bool bIsNew = !t_Client.HasSaidHello;
        if (t_Line.empty() && !bIsNew)
        {
            return;
        }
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
        // A request with no id is a notification: it runs, and nobody gets an answer
        const bool bAnswers = Request.Contains("id");
        Json Params = Request.Get("params");
        DevError Code{};
        String Error;
        const DevCommand* Command = m_Commands.Check(Request.GetString("method"), Params, Code, Error);
        if (Command == nullptr)
        {
            if (bAnswers)
            {
                Refuse(t_Client, Id, static_cast<int32>(Code), Error);
            }
            return;
        }
        ++t_Client.InFlight;
        DevReply OnReply(
            [Replies = std::weak_ptr<Outbox>(m_Replies), ClientId = t_Client.Id, Id, bAnswers](
                const bool t_Ok, const DevError t_Code, String t_Message, Json t_Result)
            {
                if (const std::shared_ptr<Outbox> Target = Replies.lock())
                {
                    Target->Push(Reply{ClientId,
                                       Id,
                                       bAnswers,
                                       t_Ok,
                                       static_cast<int32>(t_Code),
                                       std::move(t_Message),
                                       std::move(t_Result)});
                }
            });
        m_Requests.Push(RemoteRequest{Command, std::move(Params), std::move(OnReply)});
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
        if (CountClients(true) >= MaxClients)
        {
            Refuse(t_Client,
                   Id,
                   RemoteProtocol::NotPossible,
                   "the game has " + std::to_string(MaxClients) + " clients already. Close one first",
                   true);
            return;
        }
        t_Client.HasSaidHello = true;
        t_Client.Deadline = Clock::time_point::max();
        Json Result = Json::Object();
        Result.Set("protocol", static_cast<int>(RemoteProtocol::Version));
        t_Client.ToSend += ResultLine(Id, Result);
    }

    void RemoteConnections::Refuse(
        Client& t_Client, const Json& t_Id, const int32 t_Code, const StringView t_Message, const bool t_Close)
    {
        t_Client.ToSend += ErrorLine(t_Id, t_Code, t_Message);
        if (t_Close)
        {
            t_Client.CloseAfterSend = true;
            t_Client.Deadline = Clock::now() + MaxPatience;
        }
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
        if (t_Client.CloseAfterSend && t_Client.ToSend.empty())
        {
            t_Client.Connection.Close();
        }
    }
} // namespace Fling
