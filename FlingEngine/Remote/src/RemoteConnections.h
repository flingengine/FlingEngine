#pragma once

#include "FlingTypes.h"
#include "Json.h"
#include "RemoteCommands.h"
#include "RemoteProtocol.h"
#include "Socket.h"
#include "Strings/String.h"
#include "Threading/Mutex.h"
#include "Threading/ThreadQueue.h"
#include "Threading/ThreadSafety.h"

#include <atomic>
#include <memory>
#include <vector>

namespace Fling
{
    /** A request that passed the checks of the protocol, for the main thread. */
    struct RemoteRequest
    {
        String Method;
        Json Params;
        RemoteReply Reply;
    };

    /**
     * The sockets of a RemoteServer: Run is the loop of its thread. The other threads only use
     * the two queues (the requests out, the replies in) and RequestStop.
     */
    class RemoteConnections
    {
    public:
        RemoteConnections(Socket t_Listener, String t_Token);

        RemoteConnections(const RemoteConnections&) = delete;
        RemoteConnections& operator=(const RemoteConnections&) = delete;

        /** The thread's function: serve the clients until RequestStop. */
        void Run();

        /** Any thread. Run returns soon after, and sends the replies that it has first. */
        void RequestStop() { m_StopRequested.store(true, std::memory_order_release); }

        /** Main thread: give each request that came in to t_Fn. */
        template <typename Fn>
        void DrainRequests(Fn&& t_Fn)
        {
            m_Requests.Drain(t_Fn);
        }

    private:
        struct Client
        {
            uint64 Id = 0;
            Socket Connection;
            String Received;
            String ToSend;
            bool HasSaidHello = false;
            /** Close when ToSend is empty: the client broke a rule. */
            bool CloseAfterSend = false;
            /** Requests that have no answer yet. */
            uint32 InFlight = 0;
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

        /** The replies on their way to the thread. Shared, because a reply can outlive the server. */
        using Outbox = ThreadQueue<Reply>;

        void TakeReplies();
        void AcceptClients();
        void ReadFrom(Client& t_Client);
        void HandleLine(Client& t_Client, StringView t_Line);
        void HandleHello(Client& t_Client, const Json& t_Request);
        void Flush(Client& t_Client);

        /** Answer on this thread, and close the connection after it if the client broke a rule. */
        static void
        Refuse(Client& t_Client, const Json& t_Id, int32 t_Code, StringView t_Message, bool t_Close = false);

        Socket m_Listener;
        const String m_Token;
        std::vector<Client> m_Clients;
        uint64 m_NextClientId = 1;
        std::atomic<bool> m_StopRequested{false};
        ThreadQueue<RemoteRequest> m_Requests;
        std::shared_ptr<Outbox> m_Replies = std::make_shared<Outbox>();
    };
} // namespace Fling
