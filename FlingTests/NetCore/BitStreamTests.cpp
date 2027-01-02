#include "BitReader.h"
#include "BitWriter.h"
#include "SimRandom.h"

#include <algorithm>
#include <array>
#include <catch2/catch_all.hpp>
#include <random>
#include <utility>
#include <vector>

using namespace Fling;

TEST_CASE("Bits come back as they were written", "[NetCore][BitStream]")
{
    SECTION("the lowest bit is first")
    {
        std::array<uint8, 3> Buffer = {0xFF, 0xFF, 0xFF};
        BitWriter Writer(Buffer);
        Writer.Bits(1, 1);
        Writer.Bits(0b10, 2);
        Writer.Bits(0x155, 9);
        CHECK(Writer.BitCount() == 12);
        CHECK(Writer.BitsLeft() == 12);
        REQUIRE(Writer.Written().size() == 2);
        // 1, then 10, then the low 5 bits of 0x155 (10101). The rest (1010), and zeros
        CHECK(Buffer[0] == 0b10101101);
        CHECK(Buffer[1] == 0b00001010);
        CHECK(Buffer[2] == 0xFF);
    }

    SECTION("every size at every offset, with bits above the size that must not matter")
    {
        for (uint32 Offset = 0; Offset < 8; ++Offset)
        {
            for (uint32 Count = 0; Count <= 64; ++Count)
            {
                constexpr uint64 Value = 0xA5C3F00F96E1D287ull;
                std::array<uint8, 10> Buffer{};
                BitWriter Writer(Buffer);
                Writer.Bits(0, Offset);
                Writer.Bits(Value, Count);
                Writer.Bits(1, 1);
                REQUIRE_FALSE(Writer.HasOverflowed());

                BitReader Reader(Writer.Written(), Writer.BitCount());
                CHECK(Reader.Bits(Offset) == 0);
                CHECK(Reader.Bits(Count) == (Count == 64 ? Value : Value & ((1ull << Count) - 1)));
                CHECK(Reader.Bits(1) == 1);
                CHECK(Reader.BitsLeft() == 0);
                CHECK_FALSE(Reader.HasFailed());
            }
        }
    }

    SECTION("random sizes, one after the other")
    {
        SimRandom Random(7, SimRandom::StreamOf("BitStreamTests"));
        std::vector<uint8> Buffer(4096);
        BitWriter Writer(Buffer);
        std::vector<std::pair<uint64, uint32>> Items;
        while (Writer.BitsLeft() >= 64)
        {
            const uint32 Count = static_cast<uint32>(Random.RangeInclusive(1, 64));
            const uint64 Value = Random.NextU64() >> (64 - Count);
            Items.emplace_back(Value, Count);
            Writer.Bits(Value, Count);
        }
        BitReader Reader(Writer.Written());
        bool AllSame = true;
        for (const auto& [Value, Count] : Items)
        {
            AllSame = AllSame && Reader.Bits(Count) == Value;
        }
        CHECK(AllSame);
        CHECK_FALSE(Reader.HasFailed());
    }

    SECTION("bytes at an offset")
    {
        const std::array<uint8, 3> Bytes = {1, 0x80, 0xFF};
        std::array<uint8, 4> Buffer{};
        BitWriter Writer(Buffer);
        Writer.Bits(1, 3);
        Writer.Bytes(Bytes);
        BitReader Reader(Writer.Written());
        CHECK(Reader.Bits(3) == 1);
        std::array<uint8, 3> Read{};
        Reader.Bytes(Read);
        CHECK(Read == Bytes);
    }
}

TEST_CASE("A write that does not fit changes nothing", "[NetCore][BitStream]")
{
    std::array<uint8, 2> Buffer{};
    BitWriter Writer(Buffer);
    Writer.Bits(0x7FF, 11);

    SECTION("the error stays until a rewind")
    {
        Writer.Bits(0, 6);
        CHECK(Writer.HasOverflowed());
        CHECK(Writer.BitCount() == 11);
        CHECK(Writer.BitsLeft() == 0);
        // This one would fit
        Writer.Bits(1, 1);
        CHECK(Writer.BitCount() == 11);

        Writer.Rewind(9);
        CHECK_FALSE(Writer.HasOverflowed());
        CHECK(Writer.BitCount() == 9);
        // The bits that were taken out are 0 again
        CHECK(Buffer[1] == 1);
        Writer.Bits(0, 7);
        CHECK(Buffer[1] == 1);
        CHECK_FALSE(Writer.HasOverflowed());
        CHECK(Writer.BitsLeft() == 0);
        Writer.Bits(0, 0);
        CHECK_FALSE(Writer.HasOverflowed());
    }

    SECTION("more than 64 bits, bytes that do not fit, and a rewind to the future are errors")
    {
        std::array<uint8, 100> Large{};
        BitWriter Other(Large);
        Other.Bits(0, 65);
        CHECK(Other.HasOverflowed());

        Writer.Bytes(std::array<uint8, 1>{});
        CHECK(Writer.HasOverflowed());
        CHECK(Writer.BitCount() == 11);

        Writer.Rewind(11);
        Writer.Rewind(12);
        CHECK(Writer.HasOverflowed());
        CHECK(Writer.BitCount() == 11);
    }

    SECTION("no buffer")
    {
        BitWriter Nothing({});
        Nothing.Bits(0, 0);
        Nothing.Bytes({});
        CHECK_FALSE(Nothing.HasOverflowed());
        Nothing.Bits(0, 1);
        CHECK(Nothing.HasOverflowed());
        CHECK(Nothing.Written().empty());
    }
}

TEST_CASE("A read past the end gives 0, and the error stays", "[NetCore][BitStream]")
{
    const std::array<uint8, 2> Buffer = {0xFF, 0xFF};

    SECTION("bits")
    {
        BitReader Reader(Buffer, 13);
        CHECK(Reader.Bits(10) == 0x3FF);
        CHECK(Reader.BitsLeft() == 3);
        CHECK(Reader.Bits(4) == 0);
        CHECK(Reader.HasFailed());
        CHECK(Reader.BitsLeft() == 0);
        CHECK(Reader.Bits(1) == 0);
        CHECK(Reader.Bits(0) == 0);
    }

    SECTION("bytes")
    {
        BitReader Reader(Buffer, 15);
        std::array<uint8, 2> Read = {7, 7};
        Reader.Bytes(Read);
        CHECK(Reader.HasFailed());
        CHECK(Read == std::array<uint8, 2>{0, 0});
    }

    SECTION("more than 64 bits, and a size that the buffer does not have")
    {
        const std::array<uint8, 100> Large{};
        BitReader Reader(Large);
        CHECK(Reader.Bits(65) == 0);
        CHECK(Reader.HasFailed());
        CHECK(BitReader(Buffer, 17).HasFailed());
        CHECK_FALSE(BitReader(Buffer, 16).HasFailed());
    }

    SECTION("a section has its own end and its own error")
    {
        BitReader Reader(Buffer);
        Reader.Bits(3);
        BitReader Section = Reader.Section(5);
        CHECK(Section.BitsLeft() == 5);
        CHECK(Reader.BitsLeft() == 8);
        CHECK(Section.Bits(6) == 0);
        CHECK(Section.HasFailed());
        CHECK_FALSE(Reader.HasFailed());
        CHECK(Reader.Bits(8) == 0xFF);

        CHECK(Reader.Section(1).HasFailed());
        CHECK(Reader.HasFailed());
    }
}

// The fast code moves whole words. This is what it must do, one bit at a time
TEST_CASE("Bits and bytes at each offset are the same as one bit at a time", "[NetCore][BitStream]")
{
    std::mt19937 Random(5);
    uint32 Wrong = 0;
    for (uint32 Round = 0; Round < 4000; ++Round)
    {
        // The exact size, so that a sanitizer sees a byte too much. What was there before must not matter
        struct Piece
        {
            uint64 Value = 0;
            uint32 Bits = 0;
            std::vector<uint8> Bytes;
        };
        std::vector<Piece> Pieces(1 + Random() % 8);
        std::vector<bool> Expected;
        for (Piece& Item : Pieces)
        {
            if (Random() % 2 == 0)
            {
                Item.Bits = Random() % 65;
                // Also with bits above the count, which must not get in
                Item.Value = uint64{Random()} << 32 | Random();
                for (uint32 Bit = 0; Bit < Item.Bits; ++Bit)
                {
                    Expected.push_back((Item.Value >> Bit & 1) != 0);
                }
                continue;
            }
            Item.Bytes.resize(Random() % 40);
            for (uint8& Byte : Item.Bytes)
            {
                Byte = static_cast<uint8>(Random());
                for (uint32 Bit = 0; Bit < 8; ++Bit)
                {
                    Expected.push_back((Byte >> Bit & 1) != 0);
                }
            }
        }
        const std::size_t Used = (Expected.size() + 7) / 8;
        std::vector<uint8> Memory(Used + (Round % 2 == 0 ? 0 : 10));
        std::ranges::generate(Memory, [&Random]() { return static_cast<uint8>(Random()); });
        const std::vector<uint8> Before = Memory;
        BitWriter Out(Memory);
        for (const Piece& Item : Pieces)
        {
            Out.Bits(Item.Value, Item.Bits);
            Out.Bytes(Item.Bytes);
        }
        Wrong += Out.HasOverflowed() || Out.BitCount() != Expected.size() ? 1 : 0;
        for (std::size_t Bit = 0; Bit < Used * 8; ++Bit)
        {
            const bool IsSet = Bit < Expected.size() && Expected[Bit];
            Wrong += ((Memory[Bit / 8] >> (Bit % 8) & 1) != 0) != IsSet ? 1 : 0;
        }
        for (std::size_t Byte = Used; Byte < Memory.size(); ++Byte)
        {
            Wrong += Memory[Byte] != Before[Byte] ? 1 : 0;
        }

        // What has no room changes nothing, and neither does all that comes after it
        const std::vector<uint8> Written = Memory;
        Out.Bytes(std::vector<uint8>(Memory.size() - Used + 1, 0xFF));
        Out.Bits(1, 1);
        Wrong += !Out.HasOverflowed() || Out.BitCount() != Expected.size() || Memory != Written ? 1 : 0;

        BitReader In(Memory, Expected.size());
        for (const Piece& Item : Pieces)
        {
            const uint64 Mask = Item.Bits == 64 ? ~uint64{0} : (uint64{1} << Item.Bits) - 1;
            Wrong += In.Bits(Item.Bits) != (Item.Value & Mask) ? 1 : 0;
            std::vector<uint8> Bytes(Item.Bytes.size());
            In.Bytes(Bytes);
            Wrong += Bytes != Item.Bytes ? 1 : 0;
        }
        Wrong += In.HasFailed() || In.BitsLeft() != 0 ? 1 : 0;
    }
    CHECK(Wrong == 0);
}
