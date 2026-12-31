#include "NetEndpoint.h"
#include "spdlog/fmt/fmt.h"
#include "Strings/StringUtils.h"

namespace Fling
{
    std::optional<NetEndpoint> NetEndpoint::Parse(const StringView t_Text)
    {
        const std::size_t Colon = t_Text.rfind(':');
        if (Colon == StringView::npos)
        {
            return std::nullopt;
        }

        StringView Host = t_Text.substr(0, Colon);
        const bool HasBrackets = Host.size() >= 2 && Host.front() == '[' && Host.back() == ']';
        if (HasBrackets)
        {
            Host = Host.substr(1, Host.size() - 2);
        }

        // An IPv6 address has brackets, or its last group would look like the port. An IPv4 address has none
        if ((Host.find(':') != StringView::npos) != HasBrackets)
        {
            return std::nullopt;
        }

        const std::optional<IpAddress> Address = IpAddress::Parse(Host);
        uint32 Port = 0;
        if (!Address.has_value() || !StringUtils::TryParseUint32(t_Text.substr(Colon + 1), Port) || Port > 0xffff)
        {
            return std::nullopt;
        }
        return NetEndpoint{*Address, static_cast<uint16>(Port)};
    }

    String NetEndpoint::ToString() const
    {
        return Address.IsV4() ? fmt::format("{}:{}", Address.ToString(), Port)
                              : fmt::format("[{}]:{}", Address.ToString(), Port);
    }
} // namespace Fling
