#pragma once

#include "FlingIntegers.h"
#include "NetCoreAPI.h"
#include "Strings/String.h"

namespace Fling
{
    class CommandLine;

    /**
     * The times and rates of the connections of one NetDriver. The names are the keys of [Net] in EngineConf.ini. The
     * code that makes the driver reads that file, because NetCore cannot see it.
     */
    struct NETCORE_API NetSettings
    {
        /**
         * The longest time between two packets. Both sides need the same value: each takes its own for the time after
         * which the other one must have sent an ack.
         */
        uint32 HeartbeatMs = 100;

        /** Nothing arrived for this long: Unstable. */
        uint32 UnstableMs = 1000;

        /** Nothing arrived for this long: the connection ends. 0: never. */
        uint32 TimeoutMs = 10'000;

        /** A packet of the handshake is sent again after this time. */
        uint32 ConnectRetryMs = 250;

        /** The handshake ends with NoAnswer after this time. 0: never. */
        uint32 ConnectTimeoutMs = 5000;

        /** The send budget of one connection. It moves between the limits. */
        uint32 StartBytesPerSecond = 32 * 1024;
        uint32 MinBytesPerSecond = 8 * 1024;
        uint32 MaxBytesPerSecond = 256 * 1024;

        /**
         * Reads --net-timeout <ms>, which sets TimeoutMs. 0 turns both timeouts off, so a breakpoint does not end a
         * connection.
         *
         * @return False, and a text in t_OutError, when its value is not a whole number
         */
        bool ReadCommandLine(const CommandLine& t_CommandLine, String& t_OutError);

        /** An empty text when the values can be used, else what is wrong. */
        String Check() const;
    };
} // namespace Fling
