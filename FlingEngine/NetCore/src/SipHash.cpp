#include "SipHash.h"

#include <bit>
#include <cstddef>

namespace Fling
{
    namespace
    {
        void Round(std::array<uint64, 4>& t_V)
        {
            t_V[0] += t_V[1];
            t_V[1] = std::rotl(t_V[1], 13) ^ t_V[0];
            t_V[0] = std::rotl(t_V[0], 32);
            t_V[2] += t_V[3];
            t_V[3] = std::rotl(t_V[3], 16) ^ t_V[2];
            t_V[0] += t_V[3];
            t_V[3] = std::rotl(t_V[3], 21) ^ t_V[0];
            t_V[2] += t_V[1];
            t_V[1] = std::rotl(t_V[1], 17) ^ t_V[2];
            t_V[2] = std::rotl(t_V[2], 32);
        }

        void Mix(std::array<uint64, 4>& t_V, const uint64 t_Word)
        {
            t_V[3] ^= t_Word;
            Round(t_V);
            Round(t_V);
            t_V[0] ^= t_Word;
        }
    } // namespace

    uint64 SipHash(const SipKey& t_Key, const std::span<const uint8> t_Bytes)
    {
        std::array<uint64, 4> V = {t_Key[0] ^ 0x736F6D6570736575ull,
                                   t_Key[1] ^ 0x646F72616E646F6Dull,
                                   t_Key[0] ^ 0x6C7967656E657261ull,
                                   t_Key[1] ^ 0x7465646279746573ull};
        uint64 Word = 0;
        for (std::size_t Index = 0; Index < t_Bytes.size(); ++Index)
        {
            Word |= static_cast<uint64>(t_Bytes[Index]) << (8 * (Index % 8));
            if (Index % 8 == 7)
            {
                Mix(V, Word);
                Word = 0;
            }
        }
        // The last word has the bytes that are left, and the length
        Mix(V, Word | static_cast<uint64>(t_Bytes.size()) << 56);
        V[2] ^= 0xFF;
        for (int32 Count = 0; Count < 4; ++Count)
        {
            Round(V);
        }
        return V[0] ^ V[1] ^ V[2] ^ V[3];
    }
} // namespace Fling
