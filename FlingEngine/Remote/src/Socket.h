#pragma once

#include "FlingTypes.h"
#include "Strings/String.h"

#include <chrono>
#include <cstddef>
#include <vector>

namespace Fling
{
    /** A TCP socket on 127.0.0.1 that never blocks. Move only: it closes when it is destroyed. */
    class Socket
    {
    public:
        enum class IoResult : uint8
        {
            /** Some bytes moved. */
            Done,
            /** Nothing can move now: Wait, then try again. */
            WouldBlock,
            /** The other end closed the connection, or it failed. */
            Closed,
        };

        /** What to wait for, and what happened. */
        struct WaitItem
        {
            const Socket* Target = nullptr;
            bool ToRead = true;
            bool ToWrite = false;

            /** A read or an accept has something, also when the connection closed. */
            bool CanRead = false;
            bool CanWrite = false;

            /** The connection is gone in both directions, or it failed. Known also with ToRead false. */
            bool HasFailed = false;
        };

        Socket() = default;
        ~Socket() { Close(); }

        Socket(Socket&& t_Other) noexcept;
        Socket& operator=(Socket&& t_Other) noexcept;
        Socket(const Socket&) = delete;
        Socket& operator=(const Socket&) = delete;

        /** Accept connections from this computer. Port 0: any free one. */
        static Socket Listen(uint16 t_Port, uint16& t_OutPort, String& t_OutError);

        static Socket Connect(uint16 t_Port, String& t_OutError);

        /** The next connection that waits. Not open if there is none. */
        Socket Accept() const;

        bool IsOpen() const { return m_Handle != Invalid; }

        IoResult Read(char* t_Out, size_t t_Size, size_t& t_OutRead) const;

        IoResult Write(const char* t_Data, size_t t_Size, size_t& t_OutWritten) const;

        void Close();

        /** Sleep until something happens to one of the sockets, or the time is over. */
        static void Wait(std::vector<WaitItem>& t_Items, std::chrono::milliseconds t_Timeout);

    private:
        /** The system's handle: an int, or a SOCKET on Windows. Both have ~0 for none. */
        using Handle = uint64;
        static constexpr Handle Invalid = ~Handle(0);

        explicit Socket(Handle t_Handle) : m_Handle(t_Handle) {}

        /** Make a new TCP socket. Not open, with the reason, if the system refuses. */
        static Socket Make(String& t_OutError);

        bool StopBlocking() const;

        Handle m_Handle = Invalid;
    };
} // namespace Fling
