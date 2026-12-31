#pragma once

#include "FlingIntegers.h"
#include "IpAddress.h"
#include "NetCoreAPI.h"
#include "Strings/String.h"

#include <optional>

namespace Fling
{
    /** Where to send: an address and a port, in host order. "1.2.3.4:7777" or "[::1]:7777". */
    struct NETCORE_API NetEndpoint
    {
        IpAddress Address;
        uint16 Port = 0;

        /** Reads an address with a port. The port is required. A host name is not read: use HostResolver. */
        static std::optional<NetEndpoint> Parse(StringView t_Text);

        String ToString() const;

        bool operator==(const NetEndpoint&) const = default;

        /** By address, then by port. */
        bool operator<(const NetEndpoint& t_Other) const
        {
            return Address == t_Other.Address ? Port < t_Other.Port : Address < t_Other.Address;
        }
    };
} // namespace Fling
