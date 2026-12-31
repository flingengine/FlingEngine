#pragma once

#include "IpAddress.h"
#include "Strings/String.h"

#include <vector>

namespace Fling
{
    /** Asks the OS for the addresses of a host. It blocks. Empty, and a text in t_OutError, on failure. */
    std::vector<IpAddress> LookupHost(StringView t_Host, String& t_OutError);
} // namespace Fling
