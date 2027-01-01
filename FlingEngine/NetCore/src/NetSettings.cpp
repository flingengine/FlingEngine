#include "Misc/CommandLine.h"
#include "NetPacket.h"
#include "NetSettings.h"
#include "Strings/StringUtils.h"

#include <optional>

namespace Fling
{
    bool NetSettings::ReadCommandLine(const CommandLine& t_CommandLine, String& t_OutError)
    {
        const std::optional<StringView> Value = t_CommandLine.GetValueAsString("net-timeout");
        if (!Value.has_value())
        {
            return true;
        }
        uint32 Ms = 0;
        if (!StringUtils::TryParseUint32(*Value, Ms))
        {
            t_OutError = "--net-timeout needs a number of milliseconds, or 0 for no timeout";
            return false;
        }
        TimeoutMs = Ms;
        if (Ms == 0)
        {
            ConnectTimeoutMs = 0;
        }
        return true;
    }

    String NetSettings::Check() const
    {
        if (HeartbeatMs == 0 || ConnectRetryMs == 0)
        {
            return "HeartbeatMs and ConnectRetryMs must not be 0";
        }
        if (UnstableMs <= HeartbeatMs || (TimeoutMs != 0 && TimeoutMs <= UnstableMs))
        {
            return "HeartbeatMs, UnstableMs and TimeoutMs must each be longer than the one before";
        }
        if (MinBytesPerSecond < MaxPacketBytes || StartBytesPerSecond < MinBytesPerSecond ||
            MaxBytesPerSecond < StartBytesPerSecond)
        {
            return "MinBytesPerSecond must be a packet or more, and StartBytesPerSecond between it and "
                   "MaxBytesPerSecond";
        }
        return {};
    }
} // namespace Fling
