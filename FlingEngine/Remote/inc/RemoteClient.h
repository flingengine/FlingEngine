#pragma once

#include "FlingTypes.h"
#include "Json.h"
#include "RemoteSession.h"
#include "Strings/String.h"

#include <chrono>
#include <memory>

namespace Fling
{
    class TcpSocket;

    /** The outcome of RemoteClient::Call. */
    struct RemoteResult
    {
        enum class Status : uint8
        {
            Ok,
            /** The game answered with an error: Code and Error. */
            Refused,
            /** There was no answer: the connection closed, or the time ran out. */
            NoAnswer,
        };

        Status State = Status::NoAnswer;
        Json Value;
        int32 Code = 0;
        String Error;

        bool Ok() const { return State == Status::Ok; }
    };

    /** The other end of a RemoteServer, for the fling tool and the tests. It waits for each answer. One thread. */
    class RemoteClient
    {
    public:
        RemoteClient();
        ~RemoteClient();

        RemoteClient(const RemoteClient&) = delete;
        RemoteClient& operator=(const RemoteClient&) = delete;

        /** Open a connection, with no hello. */
        bool Open(uint16 t_Port, String& t_OutError);

        /** Open a connection and say hello with the token. */
        bool Connect(const RemoteSession& t_Session, String& t_OutError);

        /** Call a command and wait for its answer. */
        RemoteResult Call(StringView t_Method, const Json& t_Params);

        /** How long Call and ReadLine wait. */
        void SetTimeout(std::chrono::milliseconds t_Timeout) { m_Timeout = t_Timeout; }

        /** Send text as it is, and read one line. For tests of the protocol. */
        bool Send(StringView t_Text);
        bool ReadLine(String& t_OutLine);

    private:
        /** Null when there is no connection. */
        std::unique_ptr<TcpSocket> m_Socket;
        String m_Received;
        int64 m_NextId = 1;
        std::chrono::milliseconds m_Timeout{15000};
    };
} // namespace Fling
