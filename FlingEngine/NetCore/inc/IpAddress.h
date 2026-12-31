#pragma once

#include "FlingIntegers.h"
#include "NetCoreAPI.h"
#include "Strings/String.h"

#include <array>
#include <optional>

namespace Fling
{
    /**
     * An IPv4 or IPv6 address: 16 bytes in network order. An IPv4 address is stored as
     * ::ffff:a.b.c.d, so one type and one comparison serve both families.
     *
     * It has no zone, so a link-local IPv6 address (fe80::1%eth0) cannot be used.
     */
    struct NETCORE_API IpAddress
    {
        std::array<uint8, 16> Bytes{};

        /**
         * Reads "1.2.3.4", "::1" or "2001:db8::1". It is strict, and the same on every platform: no
         * spaces, no zone, no short IPv4 forms ("127.1"), and no leading zero in an IPv4 part, which
         * some systems read as octal.
         */
        static std::optional<IpAddress> Parse(StringView t_Text);

        static IpAddress FromV4(uint8 t_A, uint8 t_B, uint8 t_C, uint8 t_D);

        /** 127.0.0.1. This machine, also when it has no IPv6. */
        static IpAddress Loopback();

        /** All zeros (::). To bind: every address of this machine, IPv4 and IPv6. */
        static IpAddress Any();

        bool IsV4() const;

        /** True for 127.0.0.0/8 and ::1. */
        bool IsLoopback() const;

        /** The usual text: "1.2.3.4", or lowercase IPv6 with the longest run of zeros as "::" (RFC 5952). */
        String ToString() const;

        bool operator==(const IpAddress&) const = default;

        /** By bytes. The order means nothing, but it is the same on every machine. */
        bool operator<(const IpAddress& t_Other) const { return Bytes < t_Other.Bytes; }
    };
} // namespace Fling
