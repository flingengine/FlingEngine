#pragma once

#include "FlingIntegers.h"
#include "NetCoreAPI.h"

#include <array>
#include <span>

namespace Fling
{
    using SipKey = std::array<uint64, 2>;

    /**
     * SipHash-2-4: a hash that nobody can make without the key. HashText has no key, so anyone could make that one.
     */
    NETCORE_API uint64 SipHash(const SipKey& t_Key, std::span<const uint8> t_Bytes);
} // namespace Fling
