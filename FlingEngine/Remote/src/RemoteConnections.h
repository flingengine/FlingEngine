#pragma once

#include "DevTools/DevCommands.h"
#include "FlingTypes.h"
#include "Json.h"
#include "RemoteProtocol.h"
#include "Strings/String.h"
#include "TcpListener.h"
#include "Threading/Mutex.h"
#include "Threading/ThreadQueue.h"
#include "Threading/ThreadSafety.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <deque>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace Fling
{
    /** A request that passed all the checks, for the main thread. */
    struct RemoteRequest
    {
        const DevCommand* Command = nullptr;
        Json Params;
        DevReply Reply;
    };

    /**
     * The sockets of a RemoteServer: Run is the loop of its thread. The other threads only use
     * the two queues (the requests out, the replies in) and RequestStop.
     */
    class RemoteConnections
    {
    public:
        /** @param t_Commands  Must not change while this exists: the thread checks the requests against it. */
        RemoteConnections(TcpListener t_Listener, String t_Token, const DevCommands& t_Commands);

        RemoteConnections(const RemoteConnections&) = delete;
        RemoteConnections& operator=(const RemoteConnections&) = delete;

        /** The thread's function: serve the clients until RequestStop. */
        void Run();

        /** Any thread. Run returns soon after, and sends the replies that it has first. */
        void RequestStop();

        /** Main thread: run the requests in order. Start no new one after t_MaxNs. One always runs. */
        void RunRequests(int64 t_MaxNs);

    private:
        using Clock = std::chrono::steady_clock;

        struct Client
        {
            uint64 Id = 0;
            /** Nothing once it is closed. */
            std::optional<TcpSocket> Connection;
            String Received;
            String ToSend;
            bool HasSaidHello = false;
            /** Close when ToSend is empty: the client broke a rule. */
            bool CloseAfterSend = false;
            /** Requests that have no answer yet. */
            uint32 InFlight = 0;
            /** Close at this time: hello did not come, or the client does not read why it is closed. */
            Clock::time_point Deadline = Clock::time_point::max();

            bool HasLine() const { return Received.find('\n') != String::npos; }
        };

        /** An answer. The thread of the server makes its text, so the ticks do not wait for that. */
        struct Reply
        {
            uint64 ClientId = 0;
            Json Id;
            /** False for a notification: nothing is sent. */
            bool Answers = true;
            bool Ok = false;
            int32 Code = 0;
            String Message;
            Json Result;
        };

        /** What a reply needs to get to the thread. Shared, because a reply can outlive the server. */
        struct Outbox
        {
            explicit Outbox(TcpListener t_Listener) : Listener(std::move(t_Listener)) {}

            ThreadQueue<Reply> Replies;
            /** Only the thread of the server uses it. The others call its Wake, which ends the wait of that thread. */
            TcpListener Listener;
        };

        void TakeReplies();
        void AcceptClients();
        size_t CountClients(bool t_HasSaidHello) const;

        /** False: leave the requests of the client where they are, until it takes the answers that it has. */
        static bool CanServe(const Client& t_Client);

        /** One turn of a client: a bounded part of what it sent, so that the others and a stop get their turn. */
        void Serve(Client& t_Client);
        static void ReadFrom(Client& t_Client);
        void HandleLines(Client& t_Client);
        void HandleLine(Client& t_Client, StringView t_Line);
        void HandleHello(Client& t_Client, const Json& t_Request);
        void Flush(Client& t_Client);

        /** Answer on this thread, and close the connection after it if the client broke a rule. */
        static void
        Refuse(Client& t_Client, const Json& t_Id, int32 t_Code, StringView t_Message, bool t_Close = false);

        const String m_Token;
        const DevCommands& m_Commands;
        /** After a failed accept, such as no more file handles: do not try again before this. */
        Clock::time_point m_AcceptAfter{};
        std::vector<Client> m_Clients;
        uint64 m_NextClientId = 1;
        std::atomic<bool> m_StopRequested{false};
        ThreadQueue<RemoteRequest> m_Requests;
        /** Main thread only: the requests that had no time in the last frame. */
        std::deque<RemoteRequest> m_WaitingRequests;
        const std::shared_ptr<Outbox> m_Outbox;
    };
} // namespace Fling
