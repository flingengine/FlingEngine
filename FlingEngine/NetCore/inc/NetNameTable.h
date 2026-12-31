#pragma once

#include "BitReader.h"
#include "BitWriter.h"
#include "FlingIntegers.h"
#include "NetCoreAPI.h"
#include "Strings/Name.h"

#include <cstddef>
#include <span>
#include <unordered_map>
#include <vector>

namespace Fling
{
    /** A name that is known to both sides is sent as this many bits. */
    inline constexpr uint32 NetNameIdBits = 12;

    /** How many names one direction of a connection can have ids for. The others are always sent as their hash. */
    inline constexpr uint32 MaxNetNames = 1u << NetNameIdBits;

    /**
     * The names that this side sends on one connection. It gives each name an id, sends the hash with the id until the
     * other side has confirmed one of them, and only the id after that.
     *
     * The names of a lost packet need nothing: they are simply not confirmed. But when a packet is confirmed, the other
     * side must have read every name in it, before it reads any later packet. So do not use this for data that the
     * other side can skip, or that waits there until something else has arrived. Also not for bits that are copied to
     * several connections, because each has its own ids. Send the hash then (a NetWriter without a table).
     */
    class NETCORE_API NetNameSender
    {
    public:
        NetNameSender();

        void Write(BitWriter& t_Out, Name t_Name);

        /** The ids that were sent with their hash since the last TakeSent. Keep them with the packet. */
        std::vector<uint16> TakeSent();

        /** The packet with these ids has arrived. More than once is fine. */
        void Confirm(std::span<const uint16> t_Ids);

        /** For NetWriter: how many ids are waiting for TakeSent, and back to that number. */
        std::size_t SentCount() const { return m_Sent.size(); }
        void RewindSent(std::size_t t_Count);

    private:
        std::unordered_map<Name, uint16> m_Ids;
        /** One for each id. */
        std::vector<bool> m_Confirmed;
        std::vector<uint16> m_Sent;
    };

    /** The names that the other side of one connection has sent. */
    class NETCORE_API NetNameReceiver
    {
    public:
        NetNameReceiver();

        /** None, and the error of the reader, for an id that was not sent before or that was another name. */
        Name Read(BitReader& t_In);

    private:
        /** One for each id. None when it was not sent, except for the first, which is None itself. */
        std::vector<Name> m_Names;
    };
} // namespace Fling
