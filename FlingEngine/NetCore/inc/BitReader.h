#pragma once

#include "FlingIntegers.h"
#include "NetCoreAPI.h"

#include <cstddef>
#include <span>

namespace Fling
{
    /**
     * Reads what BitWriter wrote. It does not trust the data: a read past the end gives 0 and sets an error that stays,
     * and everything after it is 0 too. So the caller checks once, at the end.
     */
    class NETCORE_API BitReader
    {
    public:
        explicit BitReader(std::span<const uint8> t_Buffer);

        /** Reads only the first t_BitCount bits. It is an error when the buffer has fewer. */
        BitReader(std::span<const uint8> t_Buffer, std::size_t t_BitCount);

        /** The next t_Count bits. At most 64. */
        uint64 Bits(uint32 t_Count);

        /** Fills all of t_Out, with 0 after an error. */
        void Bytes(std::span<uint8> t_Out);

        /**
         * A reader for only the next t_BitCount bits, and this one goes on after them. An error of one does not change
         * the other, except when there are fewer bits left: then both have the error.
         */
        BitReader Section(std::size_t t_BitCount);

        /** Sets the error, for a value that the caller does not accept. */
        void Fail() { m_Failed = true; }

        bool HasFailed() const { return m_Failed; }
        std::size_t BitsLeft() const { return m_Failed ? 0 : m_End - m_Position; }

    private:
        std::span<const uint8> m_Buffer;
        /** Both in bits. */
        std::size_t m_Position = 0;
        std::size_t m_End = 0;
        bool m_Failed = false;
    };
} // namespace Fling
