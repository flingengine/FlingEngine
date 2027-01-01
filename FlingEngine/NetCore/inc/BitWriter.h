#pragma once

#include "FlingIntegers.h"
#include "NetCoreAPI.h"

#include <cstddef>
#include <span>

namespace Fling
{
    /**
     * Packs bits into a buffer that the caller owns, the lowest bit first, the same on every platform.
     *
     * A write that does not fit writes nothing and sets an error that stays, so the caller checks once, at the end.
     */
    class NETCORE_API BitWriter
    {
    public:
        explicit BitWriter(std::span<uint8> t_Buffer);

        /** Writes the lowest t_Count bits of the value. At most 64. */
        void Bits(uint64 t_Value, uint32 t_Count);

        /** Writes whole bytes. They do not have to start at a byte of the buffer. */
        void Bytes(std::span<const uint8> t_Bytes);

        /** Copies all that another writer has written. It must have no error. */
        void Append(const BitWriter& t_Other);

        /**
         * Goes back to an earlier BitCount. What was written after it is gone, and so is the error. Use it to take out
         * something that did not fit. After a NetWriter wrote here, use NetWriter::Rewind: it also takes back the ids
         * of names, which would else count as sent.
         */
        void Rewind(std::size_t t_BitCount);

        bool HasOverflowed() const { return m_Overflowed; }
        std::size_t BitCount() const { return m_Position; }
        std::size_t BitsLeft() const { return m_Overflowed ? 0 : m_Buffer.size() * 8 - m_Position; }

        /** The bytes with bits in them. The unused bits of the last one are 0. */
        std::span<const uint8> Written() const { return m_Buffer.first((m_Position + 7) / 8); }

    private:
        std::span<uint8> m_Buffer;
        /** In bits. */
        std::size_t m_Position = 0;
        bool m_Overflowed = false;
    };
} // namespace Fling
