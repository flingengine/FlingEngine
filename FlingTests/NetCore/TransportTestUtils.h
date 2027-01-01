#pragma once

#include "NetTransport.h"
#include "Strings/String.h"

#include <utility>
#include <vector>

namespace Fling::NetTest
{
    /** Sends one text. True when the transport took it. */
    inline bool SendText(NetTransport& t_Transport, const NetEndpoint& t_To, const StringView t_Text)
    {
        std::vector<uint8> Bytes(t_Text.begin(), t_Text.end());
        const Datagram Item{t_To, Bytes};
        SocketResult Result = SocketResult::Failed;
        return t_Transport.Send({&Item, 1}, Result) == 1 && Result == SocketResult::Ok;
    }

    /** Everything that has arrived: who sent it, and the text. */
    inline std::vector<std::pair<NetEndpoint, String>> ReceiveTexts(NetTransport& t_Transport)
    {
        std::vector<std::pair<NetEndpoint, String>> Texts;
        std::vector<uint8> Buffer(2048);
        while (true)
        {
            Datagram Item{{}, Buffer};
            SocketResult Result = SocketResult::Failed;
            if (t_Transport.Receive({&Item, 1}, Result) == 0)
            {
                return Texts;
            }
            Texts.emplace_back(Item.Remote, String(Item.Bytes.begin(), Item.Bytes.end()));
        }
    }
} // namespace Fling::NetTest
